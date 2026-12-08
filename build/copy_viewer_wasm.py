#!/usr/bin/env python3
"""Copies the viewer's WebAssembly Skia (out/canvaskit, made by
script/build-canvaskit) beside the viewer's page, with a gzipped copy of the
wasm, and stops the build if it's missing or was built from another
Chromium (its Skia must be this tree's).

  copy_viewer_wasm.py <in dir> <VERSION> <out dir> <depfile> <stamp>
"""
import gzip
import os
import shutil
import sys

FILES = ["airside_viewer.js", "airside_viewer.wasm"]


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read().strip()


def main():
    src, version_file, out, depfile, stamp = sys.argv[1:6]
    want = read(version_file)
    built = os.path.join(src, "VERSION")
    missing = [f for f in FILES + ["VERSION"]
               if not os.path.exists(os.path.join(src, f))]
    if missing:
        sys.exit(f"airside: the viewer's Skia isn't built "
                 f"({', '.join(missing)} missing): run "
                 f"airside/script/build-canvaskit")
    have = read(built)
    if have != want:
        sys.exit(f"airside: the viewer's Skia was built from Chromium {have}, "
                 f"this tree is {want}: run airside/script/build-canvaskit")
    os.makedirs(out, exist_ok=True)
    for f in FILES:
        shutil.copyfile(os.path.join(src, f), os.path.join(out, f))
    wasm = os.path.join(out, "airside_viewer.wasm")
    with open(wasm, "rb") as f_in, gzip.GzipFile(
            wasm + ".gz", "wb", compresslevel=9, mtime=0) as f_out:
        shutil.copyfileobj(f_in, f_out)
    inputs = [os.path.join(src, f) for f in FILES + ["VERSION"]]
    with open(depfile, "w", encoding="utf-8") as f:
        f.write(f"{stamp}: {' '.join(inputs)}\n")
    with open(stamp, "w", encoding="utf-8"):
        pass


if __name__ == "__main__":
    main()
