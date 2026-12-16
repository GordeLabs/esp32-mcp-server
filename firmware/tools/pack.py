#!/usr/bin/env python3
"""Build-time asset packer: gzips the web UI and merges board presets into one file."""
import glob
import gzip
import json
import os
import sys


def write_gz(data: bytes, out: str) -> None:
    with open(out, "wb") as f:
        f.write(gzip.compress(data, compresslevel=9, mtime=0))


def main() -> None:
    mode, src, out = sys.argv[1:4]
    if mode == "gzip":
        with open(src, "rb") as f:
            write_gz(f.read(), out)
    elif mode == "presets":
        presets = []
        for path in sorted(glob.glob(os.path.join(src, "*.json"))):
            with open(path, encoding="utf-8") as f:
                p = json.load(f)
            p["key"] = os.path.splitext(os.path.basename(path))[0]
            presets.append(p)
        write_gz(json.dumps(presets, separators=(",", ":")).encode(), out)
    else:
        sys.exit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
