---
name: airside
description: Use a real Chrome browser that looks and behaves like a person's to work with live websites - open pages, read them, click, type, fill and submit forms, answer dialogs and menus, get downloads, take screenshots, and hand a tab to the user when a person must act (sign-in, CAPTCHA, payment). Use for any task that needs a website, especially sites that block automated or headless browsers, and to test or review web apps.
---

# Airside

Real Chrome tabs that sites see as a person's. One command:

```
AIRSIDE={{AIRSIDE_CLI}}
```

Run `"$AIRSIDE" help` first; `help pages` has every option.

```
T=$("$AIRSIDE" open --fresh https://duckduckgo.com | head -1)   # prints the tab id
"$AIRSIDE" read -t $T                 # the page, things to act on numbered: [4 button: Search]
"$AIRSIDE" type @2 'ryokan kyoto' -t $T
"$AIRSIDE" press Enter -t $T
"$AIRSIDE" click @7 -t $T             # then read again
```

- Pass `-t <id>` every time; use only tabs you opened. Never `sleep`.
- Testing an app: move through it by clicking, as its user would.
- Never solve CAPTCHAs or type the user's passwords, payment details or
  codes: `"$AIRSIDE" show "Please sign in, then press Done" -t $T` hands
  the tab over and waits. In a chat, add `--link` and send the link.
- Close your tabs when done: `"$AIRSIDE" close -t $T`.
