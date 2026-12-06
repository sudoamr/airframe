#!/usr/bin/env python3
"""Finds every input that makes one Chrome install differ from another and
that pages can see, and checks each is classified in install-inputs.txt.

Two kinds of input, both implicit in Chromium:
  1. Chrome defaults that depend on the UI locale: every message in Chrome's
     locale-settings resources (*locale_settings*.grd).
  2. State Chromium reads from macOS: the system APIs below, wherever
     content/, ui/, Blink, device/, media/ or services/ call them.

install-inputs.txt classifies each one (by message name, or by API pattern
plus path):
  install   derived from the profile's install (browser/install.h)
  stock     pinned to a stock Mac's value, whatever this Mac's is
  hardware  this Mac's own, on purpose (the install is a configuration of it)
  hidden    doesn't reach pages
  todo      reaches pages from this Mac, not handled yet

Anything not classified fails the check, so a Chromium update that adds an
input can't slip through as shared state.

  install_inputs.py [--report]     (run from src/)
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(os.path.dirname(HERE))
REGISTRY = os.path.join(HERE, "install-inputs.txt")

LOCALE_GRDS = [
    "components/components_locale_settings.grd",
    "chrome/app/resources/locale_settings.grd",
    "chrome/app/resources/locale_settings_mac.grd",
    "ui/strings/app_locale_settings.grd",
]

# macOS APIs through which a Mac's state (not the page's) enters Chromium.
OS_APIS = {
    "appearance": r"effectiveAppearance|NSAppearanceNameDarkAqua|AppleInterfaceStyle",
    "accessibility": r"accessibilityDisplayShould(ReduceMotion|IncreaseContrast|ReduceTransparency|InvertColors|DifferentiateWithoutColor)",
    "system-colors": r"controlAccentColor|selectedTextBackgroundColor|selectedContentBackgroundColor|alternateSelectedControlColor|keyboardFocusIndicatorColor|AppleAccentColor|AppleHighlightColor",
    "scrollbars": r"preferredScrollerStyle|AppleShowScrollBars",
    "languages": r"AppleLanguages|preferredLanguages|currentLocale|autoupdatingCurrentLocale|CFLocaleCopyCurrent",
    "keyboard": r"TISCopyCurrentKeyboard|TISCopyCurrentKeyboardLayoutInputSource|LMGetKbdType|KBGetLayoutType",
    "timezone": r"\bNSTimeZone\b|CFTimeZoneCopy(System|Default)",
    "voices": r"AVSpeechSynthesisVoice|NSSpeechSynthesizer",
    "fonts": r"CTFontManagerCopyAvailable|availableFontFamilies|CTFontCollectionCreateFromAvailableFonts",
    "font-smoothing": r"AppleFontSmoothing|CGContextSetShouldSmoothFonts",
    "timing": r"doubleClickInterval|NSTextInsertionPointBlinkPeriod|keyRepeatInterval",
    "display": r"\bNSScreen\b|CGDisplayCopyColorSpace|maximumExtendedDynamicRangeColorComponentValue",
    "battery": r"IOPSCopyPowerSourcesInfo",
    "model": r'"hw\.model"|machdep\.cpu\.brand_string|hw\.memsize|hw\.(physical|logical)cpu',
}
SEARCH_DIRS = ["content", "ui", "third_party/blink/renderer", "third_party/blink/common",
               "device", "media", "services", "components/system_media_controls",
               "base/system", "base/i18n"]
SKIP = re.compile(r"(_unittest|_browsertest|_test|test_|_fuzzer|/test/|/testing/|_perftest|/fake_|_fake)")
EXTS = (".cc", ".mm", ".h")


def locale_messages():
    names = []
    for grd in LOCALE_GRDS:
        try:
            with open(os.path.join(SRC, grd), encoding="utf-8") as f:
                text = f.read()
        except OSError as e:
            sys.exit(f"install_inputs.py: can't read {grd}: {e}")
        for name in re.findall(r'<message name="(IDS_[A-Z0-9_]+)"', text):
            if name not in names:
                names.append(name)
    return names


def os_api_hits():
    """{(api, path)} for every non-test file using one of OS_APIS."""
    hits = set()
    for api, pattern in OS_APIS.items():
        out = subprocess.run(["git", "grep", "-l", "-E", pattern, "--"] +
                             [f"{d}/*{e}" for d in SEARCH_DIRS for e in EXTS],
                             cwd=SRC, capture_output=True, text=True).stdout
        for path in out.split():
            if SKIP.search(path):
                continue
            if not (path.endswith(".mm") or "_mac" in path or "/mac/" in path or
                    "apple" in path):
                continue  # not macOS code
            hits.add((api, path))
    return hits


def registry():
    entries = {}
    try:
        with open(REGISTRY, encoding="utf-8") as f:
            lines = f.readlines()
    except OSError as e:
        sys.exit(f"install_inputs.py: can't read {REGISTRY}: {e}")
    for line in lines:
        line = line.split("#", 1)[0].rstrip()
        if not line.strip():
            continue
        parts = line.split(None, 2)
        key, tag = parts[0], parts[1]
        entries[key] = (tag, parts[2] if len(parts) > 2 else "")
    return entries


def main():
    report = "--report" in sys.argv
    reg = registry()
    rows, missing = [], []
    for name in locale_messages():
        if name in reg:
            rows.append((name, *reg[name]))
        else:
            missing.append(name)
    for api, path in sorted(os_api_hits()):
        key = f"{api}:{path}"
        # A whole API can be classified at once with "api:*".
        entry = reg.get(key) or reg.get(f"{api}:*")
        if entry:
            rows.append((key, *entry))
        else:
            missing.append(key)
    known = {k for k, _ in [(r[0], r) for r in rows]}
    stale = [k for k in reg if k not in known and not k.endswith(":*")]
    if report or missing:
        by_tag = {}
        for key, tag, why in rows:
            by_tag.setdefault(tag, []).append((key, why))
        for tag in ("todo", "install", "stock", "hardware", "hidden"):
            for key, why in by_tag.get(tag, []):
                print(f"{tag:9} {key}  {why}")
    for key in missing:
        print(f"install-inputs.txt: {key} is not classified", file=sys.stderr)
    for key in stale:
        print(f"install-inputs.txt: {key} no longer exists", file=sys.stderr)
    todo = sum(1 for r in rows if r[1] == "todo")
    print(f"{len(rows)} classified ({todo} todo), {len(missing)} unclassified, "
          f"{len(stale)} stale", file=sys.stderr)
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
