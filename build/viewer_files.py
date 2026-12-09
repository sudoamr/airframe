#!/usr/bin/env python3
"""The viewer's built files (BUILD.gn's :viewer_files): its WebAssembly Skia
(out/canvaskit, made by script/build-canvaskit), copied beside the viewer's
page; each script and the wasm gzipped and brotli'd for a viewer far away;
and hashes.json, each file's content hash, for the URLs a share link's page
loads them from (cached for good). Stops the build if the wasm is missing or
was built from another Chromium (its Skia must be this tree's).

  viewer_files.py <canvaskit dir> <VERSION> <out dir> <depfile> <stamp>
                  <brotli> <script>...
"""
import gzip
import hashlib
import json
import os
import shutil
import subprocess
import sys

WASM_FILES = ["airside_viewer.js", "airside_viewer.wasm"]


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read().strip()


def main():
    src, version_file, out, depfile, stamp, brotli = sys.argv[1:7]
    scripts = sys.argv[7:]
    want = read(version_file)
    built = os.path.join(src, "VERSION")
    missing = [f for f in WASM_FILES + ["VERSION"]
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
    for f in WASM_FILES:
        shutil.copyfile(os.path.join(src, f), os.path.join(out, f))

    hashes = {}
    for path in [os.path.join(out, f) for f in WASM_FILES] + scripts:
        name = os.path.basename(path)
        with open(path, "rb") as f:
            data = f.read()
        hashes[name] = hashlib.sha256(data).hexdigest()[:16]
        with open(os.path.join(out, name + ".gz"), "wb") as f_out:
            with gzip.GzipFile(fileobj=f_out, mode="wb", compresslevel=9,
                               mtime=0) as z:
                z.write(data)
        subprocess.run([brotli, "-q", "11", "-w", "24", "-f", "-o",
                        os.path.join(out, name + ".br"), path], check=True)
    with open(os.path.join(out, "hashes.json"), "w", encoding="utf-8") as f:
        json.dump(hashes, f, indent=1, sort_keys=True)
        f.write("\n")

    inputs = [os.path.join(src, f) for f in WASM_FILES + ["VERSION"]]
    with open(depfile, "w", encoding="utf-8") as f:
        f.write(f"{stamp}: {' '.join(inputs)}\n")
    with open(stamp, "w", encoding="utf-8"):
        pass


if __name__ == "__main__":
    main()
