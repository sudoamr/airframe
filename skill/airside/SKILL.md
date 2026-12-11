---
name: airside
description: Use a real Chrome browser that looks and behaves like a person's to work with live websites - open pages, read them, click, type, fill and submit forms, answer dialogs and menus, get downloads, take screenshots, and hand a tab to the user when a person must act (sign-in, CAPTCHA, payment). Use for any task that needs a website, especially sites that block automated or headless browsers, and to test or review web apps.
---

# Airside

Airside runs real Chrome tabs in the background; to sites they are a
person's Chrome, so sites that block automation usually work. One command:

```
AIRSIDE={{AIRSIDE_CLI}}
```

`"$AIRSIDE" help` lists every command and option. Commands start the server
when needed (if one exits with status 69, run `"$AIRSIDE" server start` and
retry). Never `sleep` between commands: each waits for what it needs.

## Tabs and the board

There is no current tab. `open` prints the new tab's id on its first line;
pass it with `-t <id>` to every command on that tab. Use only tabs you
opened (other agents share the browser).

The user watches your work as a **board**: every page you visit, with an
arrow from the page it came from. You draw the arrows:

- Your first `open` names the board with the task, in a few words:
  `"$AIRSIDE" open https://duckduckgo.com --board="Find a quiet hotel in Lisbon"`
- In a tab, a click or `go <url>` draws an arrow from the page the tab was
  on. `back` returns to a page; what you do next branches from it.
- Another tab: `open <url> --from=t_12` draws its arrow from the page t_12
  is on now (where you found the URL), on the same board. Without `--from`
  it is a separate branch.
- Your earlier pages stay open to you. To try something else from one
  (change a search, pick another result), go back to it and act from
  there: `go b_3.2 -t t_12` returns the tab to page b_3.2 (as `back`),
  and the board branches at it. Don't start the new search from the
  result page you're on.
- Whenever you `go` or `open` a page that the current page doesn't lead
  to, pass `--from=<the page that does>`.
- Page ids are printed after each navigation (`navigated: <title> <url>
  (page b_3.2)`); `board show -b <board id>` lists all your pages with
  their tabs.

Testing an app or reviewing its screens: move through it as its user
would, clicking its links and buttons rather than typing URLs, so the
board shows the app's real flow.

## Read, act by number, read

```
"$AIRSIDE" read -t t_12
```
```
Book a trip
http://example.com/form
scrolled 0 of 2400 px, viewport 1200x900; act on [n]: click @n, type @n <text>
# Book a trip
Name [2 text: Name = ""]
Country [3 select: Country = "France" (France | Japan | Kenya)]
[4 button: Search] [5 link: Help]
```

`read` stops at 12000 characters (`read --all` for everything). Act on the
numbers:

```
"$AIRSIDE" type @2 'Sample User' -t t_12
"$AIRSIDE" select @3 Japan -t t_12
"$AIRSIDE" click @4 -t t_12
"$AIRSIDE" press Enter -t t_12          # Tab, Backspace, Meta+a ...
"$AIRSIDE" scroll 600 -t t_12           # negative scrolls up
"$AIRSIDE" go https://example.com/b -t t_12
"$AIRSIDE" back -t t_12
```

Each prints one line: `navigated: …`, `done; focus: …`, a dialog, or
`opened a new tab: t_13 …` (a link that opens a tab: use that id). After
a navigation, `read` again before acting: numbers belong to one page load.

- `shot -t t_12` saves a screenshot and prints its path; view it when
  layout or images matter.
- `eval '<js>' -t t_12` runs JavaScript (awaited) and prints the result.
- `close -t t_12 -t t_13` when done: close every tab you opened unless the
  user should see it.

## When the page asks something

- `dialog -t <id>` shows an alert, confirm, file chooser or sign-in box;
  answer `dialog accept [text|files…]` or `dialog dismiss`.
- `permission allow|block -t <id>` answers a permission prompt.
- `menu -t <id>` lists an open menu (a right click, a select); pick with
  `menu <label>`.

Input fails while one of these is open: answer it first.

## When a person must act

Never solve CAPTCHAs or type the user's passwords, payment details or
codes. Hand the tab over and wait:

```
"$AIRSIDE" show "Please sign in, then press Done" -t t_12
```

It returns when they press Done (exit 0) or dismiss it (exit 1); then go
on in the same tab. In a chat, add `--link` and send the printed link. If
the user takes a tab themselves, your commands on it wait until they let
you continue.

## More (see `help`)

Profiles (`--profile`, `--fresh` only when the user asks), downloads,
the profile's own clipboard, the tab's network and console, proxies,
`viewport 390x844` for screen sizes, and `AIRSIDE_PERSON=<your name>` so
the user sees who drives a tab.
