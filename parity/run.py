#!/usr/bin/env python3
"""run.py LABEL /path/to/Browser.app [extra args...]

Starts the parity server if needed, opens collect.html in the browser with a fresh
temporary profile (no automation, no debugging port), waits for the result, quits.
"""
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = 8737


def server_up():
    try:
        urllib.request.urlopen(f"http://127.0.0.1:{PORT}/headers", timeout=1)
        return True
    except Exception:  # noqa: BLE001
        return False


def main():
    label, app, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
    info = plistlib.load(open(os.path.join(app, "Contents", "Info.plist"), "rb"))
    exe = os.path.join(app, "Contents", "MacOS", info["CFBundleExecutable"])
    srv = None
    if not server_up():
        srv = subprocess.Popen([sys.executable, os.path.join(HERE, "serve.py"), str(PORT)])
        for _ in range(50):
            if server_up():
                break
            time.sleep(0.1)
    result = os.path.join(HERE, "results", label + ".json")
    if os.path.exists(result):
        os.remove(result)
    prof = tempfile.mkdtemp(prefix="airside-parity-")
    url = f"http://127.0.0.1:{PORT}/collect.html?label={label}"
    b = subprocess.Popen([exe, f"--user-data-dir={prof}", "--no-first-run",
                          "--no-default-browser-check", *extra, url],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(600):
            if os.path.exists(result):
                break
            time.sleep(0.1)
        else:
            sys.exit(f"{label}: no result after 60 s")
        print(f"{label}: {info.get('CFBundleShortVersionString')} -> {result}")
    finally:
        b.terminate()
        try:
            b.wait(10)
        except subprocess.TimeoutExpired:
            b.kill()
        shutil.rmtree(prof, ignore_errors=True)
        if srv:
            srv.terminate()


if __name__ == "__main__":
    main()
