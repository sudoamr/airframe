#!/usr/bin/env python3
"""Airside vs the real Google Chrome, as bot and fingerprint detectors see them.

Each check runs in a fresh Chrome profile and a fresh Airside session (new
temporary profile, no cookies), side by side, and prints only what differs.

  detect.py                 all checks
  detect.py creepjs probe   some of them
  detect.py --list

Needs: the reference Chrome at <workspace>/.ref/Google Chrome.app, the
airside server running, network access. Raw page texts go to
parity/detect/out/<check>-{chrome,airside}.txt.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
CHROME = os.path.abspath(os.path.join(HERE, "../../../../.ref/Google Chrome.app"))
CLI = os.path.join(HERE, "..", "..", "cli", "airside")


# ---- the two browsers ---------------------------------------------------------------

def chrome_js(js):
    script = 'tell application "%s" to execute active tab of front window javascript "%s"' % (
        CHROME, js.replace("\\", "\\\\").replace('"', '\\"'))
    return subprocess.run(["osascript", "-e", script], capture_output=True, text=True).stdout.strip()


def airside_js(js):
    out = subprocess.run([CLI, "eval", js], capture_output=True, text=True).stdout.strip()
    try:
        return json.loads(out) if out else ""
    except json.JSONDecodeError:
        return out


def open_both(url):
    profile = tempfile.mkdtemp(prefix="airside-detect-")
    os.makedirs(os.path.join(profile, "Default"))
    with open(os.path.join(profile, "Default", "Preferences"), "w") as f:
        json.dump({"browser": {"allow_javascript_apple_events": True}}, f)
    subprocess.run(["open", "-n", "-a", CHROME, "--args", f"--user-data-dir={profile}",
                    "--no-first-run", "--no-default-browser-check", url])
    subprocess.run([CLI, "open", url, "--fresh", "--session=detect"], capture_output=True)


def close_chrome():
    subprocess.run(["osascript", "-e", f'tell application "{CHROME}" to close front window'],
                   capture_output=True)


def page_texts(name, url, wait):
    open_both(url)
    time.sleep(wait)
    texts = {"chrome": chrome_js("document.body.innerText"),
             "airside": str(airside_js("document.body.innerText") or "")}
    close_chrome()
    os.makedirs(OUT, exist_ok=True)
    for who, text in texts.items():
        with open(os.path.join(OUT, f"{name}-{who}.txt"), "w") as f:
            f.write(text)
    return texts


def script_result(name, url, script, wait=4, settle=4):
    """Runs a probe script (sets window.__probe to a JSON string) in both."""
    open_both(url)
    time.sleep(wait)
    src = open(os.path.join(HERE, script)).read()
    chrome_js(src)
    airside_js(src)
    time.sleep(settle)
    var = "window.__gpu" if script == "gpu.js" else "window.__probe"
    res = {"chrome": chrome_js(var), "airside": airside_js(var)}
    close_chrome()
    return {k: json.loads(v) if isinstance(v, str) and v else v for k, v in res.items()}


# ---- reporting ----------------------------------------------------------------------

def show(rows):
    """rows: (what, chrome, airside). Prints the differing ones; returns their count."""
    diffs = [r for r in rows if r[1] != r[2]]
    for what, c, t in diffs:
        print(f"  ≠ {what}\n      chrome: {c}\n      airside: {t}")
    if not diffs:
        print("  = same")
    return len(diffs)


def grab(text, pattern):
    m = re.search(pattern, text)
    return m.group(1).strip() if m else None


def walk(a, b, path=""):
    if isinstance(a, dict) and isinstance(b, dict):
        rows = []
        for k in sorted(set(a) | set(b)):
            rows += walk(a.get(k), b.get(k), f"{path}.{k}" if path else k)
        return rows
    if isinstance(a, list) and isinstance(b, list) and a != b:
        sa, sb = set(map(str, a)), set(map(str, b))
        return [(path, f"+{sorted(sa - sb)}", f"+{sorted(sb - sa)}")]
    return [(path, a, b)]


# ---- checks ---------------------------------------------------------------------------

def check_fingerprint():
    t = page_texts("fingerprint", "https://demo.fingerprint.com/playground", 18)
    keys = ["browser_name", "bot", "bot_type", "tampering", "anti_detect_browser",
            "suspect_score", "default", "serif", "font"]
    rows = []
    for k in keys:
        rows.append((k, grab(t["chrome"], rf"\n{k}: ([^\n]+)"), grab(t["airside"], rf"\n{k}: ([^\n]+)")))
    return show(rows)


def check_creepjs():
    t = page_texts("creepjs", "https://abrahamjuliot.github.io/creepjs/", 25)
    pats = [r"(\d+% like headless)", r"(\d+% headless)", r"(\d+% stealth)", r"remote \((\d+)\)",
            r"lang \((\d+)\)", r"properties \((\d+)\)", r"permissions \((\d+)\)",
            r"@media: (\w+)", r"Fonts(\w+)", r"DOMRect(\w+)", r"Canvas 2d(\w+)",
            r"cores: ([^\n]+)", r"(lies \(\d+\))", r"(trash \(\d+\))"]
    return show([(p, grab(t["chrome"], p), grab(t["airside"], p)) for p in pats])


def check_browserscan():
    t = page_texts("browserscan", "https://www.browserscan.net/", 25)
    rows = [("authenticity", grab(t["chrome"], r"authenticity: (\d+%)"),
             grab(t["airside"], r"authenticity: (\d+%)"))]
    for label in ["Client Rects", "WebGPU Report", "Canvas", "WebGL", "Audio", "Fonts"]:
        p = rf"\n{re.escape(label)}\n+\s*([0-9A-F]{{8}})"
        rows.append((label, grab(t["chrome"], p), grab(t["airside"], p)))
    b = page_texts("browserscan-bot", "https://www.browserscan.net/bot-detection", 20)
    rows.append(("bot test", grab(b["chrome"], r"Test Results:\n(\w+)"), grab(b["airside"], r"Test Results:\n(\w+)")))
    return show(rows)


def check_pixelscan():
    t = page_texts("pixelscan", "https://pixelscan.net/fingerprint-check", 30)
    pats = [r"(Your Browser Fingerprint is \w+)", r"(\w+ masking detected)", r"Bot check\n+([^\n]+)"]
    return show([(p, grab(t["chrome"], p), grab(t["airside"], p)) for p in pats])


def check_dabi():
    t = page_texts("dabi", "https://deviceandbrowserinfo.com/are_you_a_bot", 20)
    rows = [("verdict", grab(t["chrome"], r"(You are \w+)"), grab(t["airside"], r"(You are \w+)"))]
    for k in re.findall(r'"(\w+)": (true|false)', t["chrome"]):
        rows.append((k[0], k[1], grab(t["airside"], rf'"{k[0]}": (true|false)')))
    return show(rows)


def check_probe():
    r = script_result("probe", "https://example.com", "probe.js")
    return show(walk(r["chrome"], r["airside"]))


def check_names():
    js = ('JSON.stringify({nav: Object.getOwnPropertyNames(Navigator.prototype).sort(),'
          ' win: Object.getOwnPropertyNames(window).filter(k => !/^\\d/.test(k)).sort(),'
          ' doc: Object.getOwnPropertyNames(Document.prototype).sort()})')
    open_both("https://example.com")
    time.sleep(5)
    c, t = json.loads(chrome_js(js)), airside_js(js)
    t = json.loads(t) if isinstance(t, str) else t
    close_chrome()
    return show(walk(c, t))


def check_gpu():
    r = script_result("gpu", "https://example.com", "gpu.js")
    return show(walk(r["chrome"], r["airside"]))


def check_clienthints():
    """What servers receive once they ask for client hints (Accept-CH)."""
    t = page_texts("clienthints", "https://browserleaks.com/client-hints", 14)
    rows = []
    for line in t["chrome"].splitlines():
        if line.startswith("Sec-CH-") or line.startswith("sec-ch-"):
            key = line.split("\t")[0].split(" ")[0]
            rows.append((key, line.strip(), next((l.strip() for l in t["airside"].splitlines()
                                                    if l.startswith(key)), None)))
    for line in t["airside"].splitlines():
        if (line.startswith("Sec-CH-") or line.startswith("sec-ch-")) and line.split("\t")[0].split(" ")[0] not in [r[0] for r in rows]:
            rows.append((line.split("\t")[0], None, line.strip()))
    return show(rows)


CHECKS = {
    "probe": check_probe, "names": check_names, "gpu": check_gpu,
    "fingerprint": check_fingerprint, "creepjs": check_creepjs,
    "browserscan": check_browserscan, "pixelscan": check_pixelscan, "dabi": check_dabi,
    "clienthints": check_clienthints,
}


def main():
    args = sys.argv[1:]
    if args == ["--list"]:
        print("\n".join(CHECKS))
        return
    names = args or list(CHECKS)
    total = 0
    for name in names:
        print(f"## {name}")
        try:
            total += CHECKS[name]()
        except Exception as e:  # keep going; one site being down shouldn't stop the rest
            print(f"  ! {e}")
            total += 1
    print(f"\n{total} difference(s)")


main()
