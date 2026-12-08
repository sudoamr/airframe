#!/usr/bin/env python3
"""Lists what //chrome plugs into the content layer that airside does not.

Pages only see Blink, and Blink's surface is the same in both (the IDL is
shared). What differs is who answers behind it: every embedder hook that
Chrome overrides and we do not falls through to content's default, which is
often empty, "no", or a test fake. This reads the source and lists them.

    python3 parity/hooks.py > docs/chrome-hooks.md

Each name is triaged in parity/hooks-triage.txt (page / person / inside /
google / n/a / done). New names after a Chromium bump show up as "?".
"""

import os
import re
import sys

SRC = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

# (interface, content header, content .cc with defaults, chrome header, ours)
INTERFACES = [
    ("ContentBrowserClient",
     "content/public/browser/content_browser_client.h",
     "content/public/browser/content_browser_client.cc",
     "chrome/browser/chrome_content_browser_client.h",
     "airside/browser/browser_client.h"),
    ("ContentRendererClient",
     "content/public/renderer/content_renderer_client.h",
     "content/public/renderer/content_renderer_client.cc",
     "chrome/renderer/chrome_content_renderer_client.h",
     "airside/renderer/renderer_client.h"),
    ("ContentClient",
     "content/public/common/content_client.h",
     "content/public/common/content_client.cc",
     "chrome/common/chrome_content_client.h",
     "airside/common/content_client.h"),
    ("ContentMainDelegate",
     "content/public/app/content_main_delegate.h",
     "content/public/app/content_main_delegate.cc",
     "chrome/app/chrome_main_delegate.h",
     "airside/app/main_delegate.h"),
    ("ContentUtilityClient",
     "content/public/utility/content_utility_client.h",
     "content/public/utility/content_utility_client.cc",
     "chrome/utility/chrome_content_utility_client.h",
     None),
    ("ContentGpuClient",
     "content/public/gpu/content_gpu_client.h",
     "content/public/gpu/content_gpu_client.cc",
     "chrome/gpu/chrome_content_gpu_client.h",
     None),
    ("WebContentsDelegate",
     "content/public/browser/web_contents_delegate.h",
     "content/public/browser/web_contents_delegate.cc",
     "chrome/browser/ui/browser_web_contents_delegate/browser_web_contents_delegate.h",
     "airside/browser/tab.h"),
    ("WebAuthenticationDelegate",
     "content/public/browser/web_authentication_delegate.h",
     "content/public/browser/web_authentication_delegate.cc",
     "chrome/browser/webauthn/chrome_web_authentication_delegate.h",
     None),
]

# Content's own binder table: an interface mentioned here next to a hook
# means a page can reach that hook.
CONTENT_BINDERS = "content/browser/browser_interface_binders.cc"
CHROME_BINDERS = ["chrome/browser/chrome_browser_interface_binders.cc",
                  "chrome/browser/chrome_content_browser_client_receiver_bindings.cc"]
BINDER_ADD = re.compile(r"(?:map->Add|AddInterface)<\s*([\w:]+)\s*>")
OUR_BINDERS = ["airside/browser/browser_client.cc"]


def read(path):
    try:
        with open(os.path.join(SRC, path), encoding="utf-8") as f:
            return f.read()
    except FileNotFoundError:
        return ""


def strip_comments(s):
    s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    s = re.sub(r"//[^\n]*", "", s)
    return re.sub(r"^\s*#[^\n]*(?:\\\n[^\n]*)*", "", s, flags=re.M)


def statements(s):
    """Splits a header into statements; inline bodies become ' {BODY}'."""
    out, cur, depth, body = [], [], 0, []
    for ch in s:
        if depth == 0:
            if ch == "{":
                depth = 1
                body = []
                continue
            cur.append(ch)
            if ch == ";":
                out.append(("".join(cur), None))
                cur = []
        else:
            if ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    text = "".join(cur)
                    if "(" in text and ")" in text:
                        out.append((text, "".join(body)))
                        cur = []
                    else:
                        cur = []  # class/namespace/enum opener; skip
                    continue
            body.append(ch)
    return out


def class_body(src, name):
    m = re.search(r"class\s+(?:[A-Z_]+_EXPORT\s+)?" + name + r"\b[^;{]*\{", src)
    if not m:
        return ""
    i, depth = m.end(), 1
    while depth and i < len(src):
        depth += {"{": 1, "}": -1}.get(src[i], 0)
        i += 1
    return src[m.end():i - 1]


NAME = re.compile(r"(~?\w+)\s*\(")


def method_name(decl):
    decl = re.sub(r"\[\[[^\]]*\]\]", "", decl)
    head = decl.split("(")[0] + "("
    names = NAME.findall(head)
    return names[-1] if names else None


def virtuals(header, cls):
    """{name: inline default body or None} for virtual methods in `cls`."""
    body = strip_comments(class_body(read(header), cls))
    out = {}
    # Only top-level statements: nested classes are flattened by
    # statements(), which is fine for these interfaces.
    for text, inline in statements(body):
        if "virtual" not in text or "~" in text:
            continue
        n = method_name(text)
        if n and n not in out:
            out[n] = inline
    return out


def overrides(header):
    if not header:
        return set()
    out = set()
    for text in re.split(r"[;{}]", strip_comments(read(header))):
        if re.search(r"\)\s*(?:const\s*)?(?:override|final)\b", text):
            n = method_name(text)
            if n:
                out.add(n)
    return out


def defaults(cc, cls):
    """{name: body} for out-of-line `cls::name(...) { body }` in `cc`."""
    src = strip_comments(read(cc))
    out = {}
    for m in re.finditer(r"\b" + cls + r"::(\w+)\s*\(", src):
        i = src.find("{", m.end())
        semi = src.find(";", m.end())
        if i < 0 or (0 <= semi < i and ")" not in src[m.end():semi]):
            continue
        depth, j = 1, i + 1
        while depth and j < len(src):
            depth += {"{": 1, "}": -1}.get(src[j], 0)
            j += 1
        out.setdefault(m.group(1), src[i + 1:j - 1])
    return out


def classify(body):
    if body is None:
        return "pure virtual / declared only"
    b = " ".join(body.split())
    if re.search(r"Echo|Fake|ForTesting|Mock", b):
        return "TEST FAKE"
    if b in ("", "NOTREACHED();"):
        return "does nothing"
    if re.fullmatch(r"return (nullptr|false|std::nullopt|\{\}|0|std::string\(\)|"
                    r"std::u16string\(\)|GURL\(\)|base::FilePath\(\)|"
                    r"std::vector<[^>]*>\(\)|[A-Za-z:]*k?None[A-Za-z]*|"
                    r"[A-Za-z:]*kDefault|true|\w+\(\));", b):
        return "returns " + b[len("return "):-1]
    m = re.fullmatch(r"std::move\(\w+\)\.Run\((false|std::nullopt|nullptr|\{\}|"
                     r"[A-Za-z:]*k\w+)?\);", b)
    if m:
        return "answers " + (m.group(1) or "()")
    if re.fullmatch(r"static base::NoDestructor<\w+> \w+; return \w+\.get\(\);", b):
        return "content's base delegate"
    return "has logic"


def binder_hooks():
    """hook name -> interfaces content binds through it."""
    src = strip_comments(read(CONTENT_BINDERS))
    out = {}
    for m in re.finditer(r"map->Add<([\w:]+)>\((.*?)\);", src, flags=re.S):
        iface = m.group(1).split("::")[-1]
        for hook in re.findall(r"(?:browser_client|browser\(\))->(\w+)|"
                               r"ContentBrowserClient::(\w+)", m.group(2)):
            name = hook[0] or hook[1]
            out.setdefault(name, set()).add(iface)
    return out


_CALLERS = None


def callers(name):
    """content/ and third_party/blink/ files (non-test) that call `name`."""
    global _CALLERS
    if _CALLERS is None:
        _CALLERS = {}
        for top in ("content/browser", "content/renderer", "content/common",
                    "content/app", "content/gpu", "content/utility",
                    "content/child"):
            for d, _, files in os.walk(os.path.join(SRC, top)):
                for f in files:
                    if not f.endswith((".cc", ".mm")) or "test" in f:
                        continue
                    path = os.path.join(d, f)
                    rel = os.path.relpath(path, SRC)
                    try:
                        with open(path, encoding="utf-8") as fh:
                            text = fh.read()
                    except (UnicodeDecodeError, OSError):
                        continue
                    for m in set(re.findall(r"(?:->|\.|::)(\w+)\(", text)):
                        _CALLERS.setdefault(m, []).append(rel)
    skip = ("content_browser_client.cc", "content_renderer_client.cc",
            "content_client.cc", "content_main_delegate.cc",
            "web_contents_delegate.cc", "web_authentication_delegate.cc",
            "content_utility_client.cc", "content_gpu_client.cc")
    return sorted(c for c in _CALLERS.get(name, []) if not c.endswith(skip))


def chrome_binders():
    names = set()
    for p in CHROME_BINDERS:
        names |= set(BINDER_ADD.findall(strip_comments(read(p))))
    ours = set()
    for p in OUR_BINDERS:
        ours |= set(BINDER_ADD.findall(strip_comments(read(p))))
    short = lambda s: {x.split("::")[-1] for x in s}
    return sorted(short(names) - short(ours))


def blink_users(iface):
    """Blink renderer module directories that request `iface`."""
    hits = set()
    root = os.path.join(SRC, "third_party/blink/renderer/modules")
    pat = re.compile(r"\bmojom::(?:blink::)?" + re.escape(iface) + r"\b")
    for d, _, files in os.walk(root):
        for f in files:
            if f.endswith((".cc", ".h")) and "test" not in f:
                try:
                    with open(os.path.join(d, f), encoding="utf-8") as fh:
                        if pat.search(fh.read()):
                            hits.add(os.path.relpath(d, root).split(os.sep)[0])
                except (UnicodeDecodeError, OSError):
                    pass
    return sorted(hits)


TAGS = ["page", "person", "inside", "google", "n/a", "done", "?"]
PARTIAL = "partial"


def triage():
    out = {}
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "hooks-triage.txt")
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = re.split(r"\s{2,}", line, maxsplit=2)
            out[parts[0]] = (parts[1], parts[2] if len(parts) > 2 else "")
    return out


def main():
    reach = binder_hooks()
    tri = triage()
    counts = {t: 0 for t in TAGS}
    sections = []
    for cls, h, cc, chrome_h, ours_h in INTERFACES:
        v = virtuals(h, cls)
        d = defaults(cc, cls)
        chrome, ours = overrides(chrome_h), overrides(ours_h)
        missing = sorted(n for n in v if n in chrome and n not in ours)
        rows = []
        for n in missing:
            body = v[n] if v[n] is not None else d.get(n)
            tag, note = tri.get(n, ("?", ""))
            counts[tag] = counts.get(tag, 0) + 1
            ifaces = ", ".join(sorted(reach.get(n, ())))
            if not ifaces and n.startswith("Bind"):
                ifaces = n[len("Bind"):]
            where = ", ".join(os.path.basename(c).rsplit(".", 1)[0]
                              for c in callers(n)[:3])
            rows.append((TAGS.index(tag) if tag in TAGS else 99, n, tag, note,
                         classify(body), ifaces, where))
        head = (f"{len(v)} hooks; Chrome overrides {len(chrome & set(v))}, "
                f"airside {len(ours & set(v))}; {len(missing)} Chrome-only.")
        sections.append((cls, head, sorted(rows)))
    extra = chrome_binders()
    irows = []
    for i in extra:
        tag, note = tri.get(i, ("?", ""))
        counts[tag] = counts.get(tag, 0) + 1
        irows.append((TAGS.index(tag) if tag in TAGS else 99, i, tag, note,
                      ", ".join(blink_users(i))))
    irows.sort()
    seen = {r[1] for _, _, rows in sections for r in rows} | set(extra)
    partial = sorted(n for n, (tag, _) in tri.items() if tag == PARTIAL)
    for stale in sorted(set(tri) - seen - set(partial)):
        print(f"hooks-triage.txt: {stale} is not a Chrome-only hook any more",
              file=sys.stderr)

    print("# What //chrome plugs into content that airside does not\n")
    print("Generated by `parity/hooks.py` from the Chromium source; triage in "
          "`parity/hooks-triage.txt`. Pages only see Blink, whose surface is "
          "the same in both; what differs is who answers behind it. Each row "
          "is a hook Chrome implements and airside leaves to content's "
          "default.\n")
    print("Tags: **page** a page can tell; **person** needs a person's "
          "answer; **inside** process model, caches (memory, timing); "
          "**google** Google service; **n/a** not this product or platform; "
          "**done** handled another way.\n")
    print("| tag | count |\n|---|---|")
    for t in TAGS:
        if counts.get(t):
            print(f"| {t} | {counts[t]} |")
    print()
    for cls, head, rows in sections:
        print(f"## {cls}\n\n{head}\n")
        if not rows:
            continue
        print("| tag | hook | note | content's default | called from |")
        print("|---|---|---|---|---|")
        for _, n, tag, note, kind, ifaces, where in rows:
            name = f"**{n}**" if tag == "page" else n
            mojo = f" ({ifaces})" if ifaces else ""
            print(f"| {tag} | {name}{mojo} | {note} | {kind} | {where} |")
        print()
    print("## Overridden in part\n")
    print("Hooks airside overrides where Chrome still does more.\n")
    print("| hook | what airside does, what's missing |")
    print("|---|---|")
    for n in partial:
        print(f"| {n} | {tri[n][1]} |")
    print()
    print("## Interfaces only //chrome binds\n")
    print(f"{len(extra)} interfaces in {', '.join(f'`{p}`' for p in CHROME_BINDERS)} that airside does not "
          "bind. A page asking for an unbound interface gets its renderer "
          "killed (content reports a bad message).\n")
    print("| tag | interface | note | blink modules |")
    print("|---|---|---|---|")
    for _, i, tag, note, users in irows:
        name = f"**{i}**" if tag == "page" else i
        print(f"| {tag} | {name} | {note} | {users} |")


if __name__ == "__main__":
    main()
