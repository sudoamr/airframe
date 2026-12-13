#!/usr/bin/env python3
"""Generates Chrome's default web font settings for every UI locale from
Chrome's own resources: chrome/app/resources/locale_settings_<platform>.grd
(en-US; mac or linux) and its translations,
platform_locale_settings/locale_settings_<platform>_<l>.xtb,
which chrome/browser/ui/prefs/prefs_tab_helper.cc registers as the font
prefs (font families per family and script, and the minimum logical font
size).

  gen_font_defaults.py <locale_settings_mac.grd> <out.h>
"""
import glob
import os
import re
import sys

# IDS_<FAMILY>_FONT_FAMILY[_<SCRIPT>] -> (WebPreferences map, ISO 15924 script)
FAMILIES = {"STANDARD": "standard", "FIXED": "fixed", "SERIF": "serif",
            "SANS_SERIF": "sans_serif", "CURSIVE": "cursive", "FANTASY": "fantasy",
            "MATH": "math"}
SCRIPTS = {"": "Zyyy", "JAPANESE": "Jpan", "KOREAN": "Hang", "SIMPLIFIED_HAN": "Hans",
           "TRADITIONAL_HAN": "Hant", "DEVANAGARI": "Deva", "ARABIC_NASTALIQ": "Aran",
           "ARABIC": "Arab", "CYRILLIC": "Cyrl", "GREEK": "Grek"}

# The prefs prefs_tab_helper.cc's kFontDefaults registers on macOS.
MAC = {("standard", "Zyyy"), ("fixed", "Zyyy"), ("serif", "Zyyy"), ("sans_serif", "Zyyy"),
       ("cursive", "Zyyy"), ("fantasy", "Zyyy"), ("math", "Zyyy"),
       ("standard", "Jpan"), ("fixed", "Jpan"), ("serif", "Jpan"), ("sans_serif", "Jpan"),
       ("standard", "Hang"), ("serif", "Hang"), ("sans_serif", "Hang"),
       ("standard", "Hans"), ("serif", "Hans"), ("sans_serif", "Hans"),
       ("standard", "Hant"), ("serif", "Hant"), ("sans_serif", "Hant"),
       ("standard", "Deva"), ("fixed", "Deva"), ("serif", "Deva"), ("sans_serif", "Deva"),
       ("standard", "Aran"), ("serif", "Aran"), ("sans_serif", "Aran"),
       ("cursive", "Hans"), ("cursive", "Hant")}

# Windows registers these besides (kFontDefaults' IS_WIN block), for the
# Windows persona (airside_win_text) built from locale_settings_win.grd.
WIN = MAC | {("fixed", "Arab"), ("sans_serif", "Arab"),
             ("standard", "Cyrl"), ("fixed", "Cyrl"), ("serif", "Cyrl"), ("sans_serif", "Cyrl"),
             ("standard", "Grek"), ("fixed", "Grek"), ("serif", "Grek"), ("sans_serif", "Grek"),
             ("fixed", "Hang"), ("cursive", "Hang"), ("fixed", "Hans"), ("fixed", "Hant")}
PREFS = MAC

FONT_ID = re.compile(r"IDS_([A-Z_]+?)_FONT_FAMILY_?([A-Z_]*)$")


def key_of(name):
    """(family, script) for a font message name, or None."""
    m = FONT_ID.match(name)
    if not m or m.group(1) not in FAMILIES or m.group(2) not in SCRIPTS:
        return None
    key = (FAMILIES[m.group(1)], SCRIPTS[m.group(2)])
    return key if key in PREFS else None


def cstr(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    global PREFS
    grd, out = sys.argv[1], sys.argv[2]
    windows = os.path.basename(grd) == "locale_settings_win.grd"
    if windows:
        PREFS = WIN
    text = open(grd, encoding="utf-8").read()
    base = {}
    min_logical = None
    alt_fixed = None
    for name, value in re.findall(r'<message name="(IDS_[A-Z_]+)"[^>]*>\s*(.*?)\s*</message>',
                                  text, re.S):
        if name == "IDS_MINIMUM_LOGICAL_FONT_SIZE":
            min_logical = int(value)
        elif name == "IDS_FIXED_FONT_FAMILY_ALT_WIN":
            alt_fixed = value.strip()
        elif key_of(name):
            base[key_of(name)] = value.strip()
    assert base and min_logical is not None

    # The translations (by message name), per locale.
    fonts = {}     # locale -> {(family, script): value}
    minimums = {}  # locale -> size
    # locale_settings_<platform>.grd's translations:
    # platform_locale_settings/locale_settings_<platform>_<locale>.xtb.
    platform = os.path.basename(grd)[:-len(".grd")]
    xtbs = os.path.join(os.path.dirname(grd), "platform_locale_settings",
                        platform + "_*.xtb")
    for xtb in sorted(glob.glob(xtbs)):
        locale = os.path.basename(xtb)[len(platform) + 1:-len(".xtb")]
        if locale.endswith("-XA") or locale.endswith("-XB"):
            continue
        for name, value in re.findall(r'<translation id="(IDS_[A-Z_]+)">([^<]*)</translation>',
                                      open(xtb, encoding="utf-8").read()):
            if name == "IDS_MINIMUM_LOGICAL_FONT_SIZE":
                minimums[locale] = int(value.strip())
            elif key_of(name) and value.strip() != base[key_of(name)]:
                fonts.setdefault(locale, {})[key_of(name)] = value.strip()

    # Windows with ClearType on (its default) swaps a Courier default fixed
    # font for IDS_FIXED_FONT_FAMILY_ALT_WIN, Consolas (prefs_tab_helper.cc's
    # ShouldUseAlternateDefaultFixedFont).
    if windows and alt_fixed:
        def cleartype(value):
            return alt_fixed if value.lower().startswith("courier") else value
        base[("fixed", "Zyyy")] = cleartype(base[("fixed", "Zyyy")])
        for overrides in fonts.values():
            if ("fixed", "Zyyy") in overrides:
                overrides[("fixed", "Zyyy")] = cleartype(overrides[("fixed", "Zyyy")])
                if overrides[("fixed", "Zyyy")] == base[("fixed", "Zyyy")]:
                    del overrides[("fixed", "Zyyy")]

    with open(out, "w", encoding="utf-8") as f:
        f.write("// Generated by airside/build/gen_font_defaults.py from\n")
        f.write("// chrome/app/resources/locale_settings_mac.grd and its translations.\n")
        f.write("// Do not edit.\n\n")
        f.write("#ifndef AIRSIDE_FONT_DEFAULTS_H_\n#define AIRSIDE_FONT_DEFAULTS_H_\n\n")
        f.write("#include <array>\n\nnamespace airframe {\n\n")
        f.write("struct FontDefault {\n  const char* family;\n  const char* script;\n"
                "  const char* value;  // a leading comma: the first installed of the list\n};\n\n")
        f.write("// en-US's (the .grd's).\n")
        rows = sorted(base.items())
        f.write(f"inline constexpr std::array<FontDefault, {len(rows)}> kChromeFontDefaults = {{{{\n")
        for (family, script), value in rows:
            f.write(f'    {{"{family}", "{script}", {cstr(value)}}},\n')
        f.write("}};\n\n")
        f.write("struct LocaleFontDefault {\n  const char* locale;\n  FontDefault font;\n};\n\n")
        f.write("// Where a UI locale's translation differs from en-US's.\n")
        overrides = [(l, k, v) for l in sorted(fonts) for k, v in sorted(fonts[l].items())]
        f.write(f"inline constexpr std::array<LocaleFontDefault, {len(overrides)}> "
                f"kChromeLocaleFontDefaults = {{{{\n")
        for locale, (family, script), value in overrides:
            f.write(f'    {{"{locale}", {{"{family}", "{script}", {cstr(value)}}}}},\n')
        f.write("}};\n\n")
        f.write("struct LocaleFontSize {\n  const char* locale;\n  int size;\n};\n\n")
        f.write("// IDS_MINIMUM_LOGICAL_FONT_SIZE: en-US's, then each translation.\n")
        f.write(f"inline constexpr int kChromeMinimumLogicalFontSize = {min_logical};\n")
        mins = sorted(minimums.items())
        f.write(f"inline constexpr std::array<LocaleFontSize, {len(mins)}> "
                f"kChromeLocaleMinimumLogicalFontSize = {{{{\n")
        for locale, size in mins:
            f.write(f'    {{"{locale}", {size}}},\n')
        f.write("}};\n\n}  // namespace airframe\n\n#endif  // AIRSIDE_FONT_DEFAULTS_H_\n")


main()
