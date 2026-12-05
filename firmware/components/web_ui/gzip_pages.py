#!/usr/bin/env python3
"""Build-time step: gzip the web_ui pages for embedding.

Browsers decode `Content-Encoding: gzip` transparently, so this saves
~6.5KB of flash with no firmware decompressor involved (a zstd port
would cost more code than these two small pages save, and zstd
content-encoding is not universally supported by browsers).

Output is deterministic (mtime=0). Run automatically by CMake on every
build when a page changes; the .gz files are gitignored build output.
"""

from __future__ import annotations

import argparse
import gzip
from pathlib import Path


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", type=Path, required=True, help="html/ dir holding *.html")
    args = parser.parse_args()

    pages = sorted(args.dir.glob("*.html"))
    if not pages:
        raise SystemExit(f"no *.html pages in {args.dir}")
    for src in pages:
        out = src.with_name(src.name + ".gz")
        with open(out, "wb") as f:
            with gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=f, mtime=0) as gz:
                gz.write(src.read_bytes())
        print(f"{src.name} ({src.stat().st_size} B) -> {out.name} ({out.stat().st_size} B)")


if __name__ == "__main__":
    main()
