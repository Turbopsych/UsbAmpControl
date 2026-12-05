#!/usr/bin/env python3
"""Deterministically gzip-compress a single web asset at build time.

Produces reproducible gzip output across Windows, Linux, and macOS by clearing
the embedded filename and mtime fields and writing OS byte 0xFF (unknown), then
verifies round-trip decompression before atomically replacing the target file.
"""

from __future__ import annotations

import argparse
import gzip
import io
import os
import pathlib
import sys
import tempfile


def compress_bytes(raw: bytes) -> bytes:
    buf = io.BytesIO()
    with gzip.GzipFile(
        filename="", mode="wb", compresslevel=9, fileobj=buf, mtime=0
    ) as gz:
        gz.write(raw)
    compressed = buf.getvalue()
    if gzip.decompress(compressed) != raw:
        raise RuntimeError("Gzip round-trip verification failed")
    return compressed


def compress_file(src: pathlib.Path, dst: pathlib.Path) -> tuple[int, int]:
    raw = src.read_bytes()
    compressed = compress_bytes(raw)
    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(
        prefix=f".{dst.name}.", suffix=".tmp", dir=str(dst.parent)
    )
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(compressed)
        os.replace(tmp_name, dst)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise
    return len(raw), len(compressed)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Deterministically gzip-compress a build-time web asset."
    )
    parser.add_argument("input", type=pathlib.Path, help="Source asset file")
    parser.add_argument("output", type=pathlib.Path, help="Destination .gz file")
    args = parser.parse_args(argv)
    compress_file(args.input, args.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
