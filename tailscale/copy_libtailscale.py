#!/usr/bin/env python3
"""Copies the libtailscale that script/build-libtailscale built for this
target into the build, and stops the build if it's missing or was built from
another pin than tailscale/libtailscale.version.

  copy_libtailscale.py <built dir> <pin file> <out dir> <depfile> <stamp>
"""
import os
import shutil
import sys

FILES = ["libtailscale.a", "tailscale.h"]


def pin(path):
    with open(path, encoding="utf-8") as f:
        return {k: v for k, _, v in (line.strip().partition("=")
                                     for line in f)
                if v and not k.startswith("#")}


def main():
    src, pin_file, out, depfile, stamp = sys.argv[1:6]
    missing = [f for f in FILES + ["version"]
               if not os.path.exists(os.path.join(src, f))]
    if missing:
        sys.exit(f"airside: libtailscale isn't built for this target "
                 f"({src}: {', '.join(missing)} missing): run "
                 f"airside/script/build-libtailscale")
    want, have = pin(pin_file), pin(os.path.join(src, "version"))
    if want != have:
        sys.exit(f"airside: libtailscale in {src} was built from {have}, the "
                 f"pin is {want}: run airside/script/build-libtailscale")
    os.makedirs(out, exist_ok=True)
    for f in FILES:
        shutil.copyfile(os.path.join(src, f), os.path.join(out, f))
    inputs = [os.path.join(src, f) for f in FILES + ["version"]]
    with open(depfile, "w", encoding="utf-8") as f:
        f.write(f"{stamp}: {' '.join(inputs)}\n")
    with open(stamp, "w", encoding="utf-8"):
        pass


if __name__ == "__main__":
    main()
