---
name: airside
description: Use a real Chrome browser that looks and behaves like a person's to work with live websites - open pages, read them, click, type, scroll, fill and submit forms, upload files, answer dialogs, menus and permission prompts, get downloads, take screenshots, and hand a tab to the user when a person must act (sign-in, CAPTCHA, payment). Use for any task that needs a website, especially sites that block automated or headless browsers.
---

# Airside

Airside runs real Chrome tabs in the background on this Mac. To sites they are
an ordinary person's Chrome: input goes through a model of a human hand
(trackpad scrolls, mouse paths, typing rhythm), so sites that block automation
usually work (https://airside.run). You drive it with one command:

```
AIRSIDE={{AIRSIDE_CLI}}
```

Run `"$AIRSIDE" help` for every command and option. Commands start the
server when it isn't running (on a Mac, Airside opens in the menu bar); if one
still exits with status 69 ("server not running"), run `"$AIRSIDE" server
start` and retry. Tabs survive server restarts and updates with the same ids
and history.

## Every command names its tab

There is no current tab. `open` prints the new tab's id on its first line;
keep it, and pass it with `-t <id>` to every command on that tab:

```
"$AIRSIDE" open https://example.com
t_12
opened a new tab: Example Domain  https://example.com/
"$AIRSIDE" read -t t_12
"$AIRSIDE" click @4 -t t_12
```

`-t` can go anywhere in the line. Several tabs means several ids: keep track
of which is which. A command without `-t` fails with "which tab?". Never
use a tab you didn't open or the user didn't give you: other agents may be
working in the same profile at the same time. `"$AIRSIDE" ls` lists the
profiles and their tabs, and marks `(yours)` the ones you opened.

**Name your board once.** The user sees your work as a board: every tab
you open for the task, and how you got to each page. Give your first `open`
the task in a few words, as the user would say it:
`"$AIRSIDE" open <url> --board="Find a ryokan in Kyoto, 12–14 May"` (or
`export AIRSIDE_BOARD="..."` once, which every `open` then uses). Your
later `open`s with the same title go on the same board, and so do tabs your
pages open. Keep `-t` on every command as above: the board doesn't pick a
tab. Without a board, `open` starts a new one named after the page; rename
it with `"$AIRSIDE" board title "<your task>" -b <board id>` (open prints
the id). One task, one board: don't start a board per tab.

**Which profile.** Open tabs with plain `"$AIRSIDE" open <url>`: they go to
the profile the user chose for agents (Default unless they changed it), with
their cookies and logins. Don't make profiles of your own:

- `--profile=<name>` only when the user names a profile.
- `--fresh` only when the user asks for a clean, logged-out or throwaway
  identity. It makes one temporary profile and prints its id; open the rest
  of the job's tabs in that same one with `--profile=<that id>`, never a new
  `--fresh` per tab.

## Workflow: read, act by number, read

1. **Open** a tab, once, to start. It returns once the page can be used (no
   `sleep` needed). Then stay in it, as a person does: `go <url> -t <id>`
   loads another page in it (as the address bar), and `back` / `forward`
   are the toolbar's buttons. Each prints `navigated: <title> <url>`. Open
   another tab only when the job needs two pages at once.
2. **Read** it: its text in reading order, with every link, button and
   field numbered in place.
   ```
   "$AIRSIDE" read -t t_12
   ```
   ```
   Book a trip
   http://example.com/form
   scrolled 0 of 2400 px, viewport 1200x900; act on [n]: click @n, type @n <text>

   # Book a trip
   Fill in the form and press Search. [1 link: Next page]
   Name [2 text: Name = ""]
   Country [3 select: Country = "France" (France | Japan | Kenya)]
   [4 button: Search]
   ```
   It stops at 12000 characters (`read --all` for everything).
3. **Act** on those numbers, like a person:
   ```
   "$AIRSIDE" click @4 -t t_12           # scrolls to it first if needed
   "$AIRSIDE" type @2 'Sample User' -t t_12  # clicks the field, then types
   "$AIRSIDE" select @3 Japan -t t_12
   "$AIRSIDE" press Enter -t t_12        # Tab, Backspace, Meta+a, Shift+Tab ...
   "$AIRSIDE" scroll 600 -t t_12         # down; negative scrolls up
   ```
   Follow links by clicking them rather than `go` to their URLs. Each
   prints what happened in one line: `navigated: <title> <url>` (it waited
   for the new page), `done; focus: email field`, a dialog, or a new tab. A
   link that opens a new tab (`target=_blank`, a pop-up) gives its id:
   `opened a new tab: t_13 … (-t t_13 to use it)`; use that id for it, and
   close it when you're done with it. Then `read` again: numbers stay with
   their elements on the same page; after a navigation, read the new page
   first. Targets can also be `css=<selector>` or `x,y` (CSS px in the
   viewport); `type <text>` types into whatever has focus. Long text (over
   100 characters) goes in as a paste (`--keys` to type it anyway).
4. **Look** when layout or images matter: `shot -t <id>` saves the viewport
   as a small JPEG (1x, at most 1568 px) and prints its path; view it.
   `shot --full` is 2x PNG.
5. **Script** reads with `eval` (JavaScript in an isolated world the page
   can't see; prints the value as JSON). Promises are awaited:
   ```
   "$AIRSIDE" eval '[...document.querySelectorAll("h2")].map(h => h.innerText)' -t t_12
   "$AIRSIDE" eval 'await (await fetch("/api/me")).json()' -t t_12
   ```
6. **Close** yours when you're done: `close -t t_12` (`close -t t_12 -t
   t_13` for several). Before you finish a job, close every tab you opened,
   unless the user should see it. `close --profile -t <id>` closes all of
   that tab's profile's tabs (a `--fresh` profile is erased with them; don't
   use it on the user's profiles).

Never `sleep` between commands: they wait for what they need. A command
gives up after 60 s with a message (`RPC_TIMEOUT=<s>` for longer).

## When the page asks something

All of these take `-t <id>` too.

- `dialog` shows what the page is asking (alert, confirm, prompt, "Leave
  site?", a file chooser, a sign-in box, "Open app?"). Answer with
  `dialog accept [text]`, `dialog accept <file>...` for a file chooser,
  `dialog accept <user> <password>` for HTTP sign-in, or `dialog dismiss`.
  While a dialog blocks the page, input and `eval` fail with a `dialog` error:
  answer it first.
- `permission` shows a permission prompt (location, camera, notifications...);
  answer `permission allow [--once]`, `block` or `dismiss`. Only allow what
  the task needs.
- `popups` lists pop-ups Chrome blocked; `popups open <id>` opens one and
  prints the new tab's id.
- **Menus:** a `<select>` or a right click (`click <target> --right`) opens a
  menu. `menu` lists its items (`#n`, `[...]` can't be picked); pick with
  `menu <label>` or `menu '#3'`, or close it with `menu dismiss`. Shortcut
  for a `<select>`: `select 'css=select#country' Japan -t <id>`. While a
  menu is open, input fails with a `menu` error: pick or close first.

## Downloads and the clipboard

These belong to the tab's profile: pass `-t <id>` (or `--profile=<name>`).

- Downloads stay in the profile, on the server: `downloads -t <id>` lists
  them, `downloads wait -t <id>` waits for the newest to finish and prints
  its path, `downloads get <id> [file]` copies it here. `downloads send <id>`
  gives one to the user (saved in their Downloads); only do that when they
  want it.
- The profile has its own clipboard, never the user's: `clipboard -t <id>`
  shows what was copied (`press Meta+c` after selecting), and
  `clipboard set <text> -t <id>` then `press Meta+v` pastes like a person.

## The page's network and console

Seeing and steering a tab's network is invisible to the site (it sees only
the outcome; a held request just looks slow). Each is the tab's own:

```
"$AIRSIDE" network -t t_12             # its requests: id, status, method, type, url, size, time
"$AIRSIDE" network --filter=api/ --json -t t_12 | jq .   # full records: headers, timing...
"$AIRSIDE" network body r_12 -t t_12   # a response body, raw (--request: what was sent)
"$AIRSIDE" console -t t_12             # console.*, uncaught errors, failed loads
```

Change what the page gets with a rule (until removed), then look:

```
"$AIRSIDE" network rule api/me --set 'name="Bartholomew Alexander Montgomery-Fitzgerald III"' -t t_12
"$AIRSIDE" reload -t t_12 && "$AIRSIDE" shot long.png -t t_12 && "$AIRSIDE" network rule rm --all -t t_12
```

Rules take a part of the URL, a glob or `/regex/`, and the edits
`--set path=value` (a JSON path; the value is JSON), `--replace old new`,
`--header 'k: v'`, `--status N`, `--body @file`, `--block`,
`--fail ERR_CONNECTION_REFUSED`, `--throttle slow-3g|offline`
(`--request` edits the request instead). `--status` with `--body` mocks it.
To hold requests and decide one by one: `network break <url> [--response]`,
then `network wait` (the next held one) and `network continue <id> [edits]`;
a held request goes on by itself after 60 s. `network fetch <url>` asks
with the profile's cookies (`--like <id>` repeats a logged request).
`network rules` lists the tab's rules and breakpoints; remove them when done.

## When a person must act

Never try to solve CAPTCHAs or bot challenges, and never type the user's
passwords, payment details or one-time codes unless they gave them to you for
this. Hand the tab to the user instead:

```
"$AIRSIDE" show "Please sign in, then press Done" -t t_12
```

The tab appears on screen as a card; the command waits until they press Done
(exit 0) or dismiss it (exit 1). Then continue in the same tab: the profile
keeps what they did.

When you talk to the user in a chat (they may be on their phone, away from
this Mac), add `--link`:

```
"$AIRSIDE" show "Please sign in, then press Done" --link -t t_12
```

It prints a one-time link to the tab (`https://<their hostname>/s/…`) and
then waits the same way. Send that URL to the user in the chat: it opens the
tab on their phone or any computer, live, where they sign in (or enter the
code, solve the challenge) and press Done. It goes through their own relay
and lasts 15 minutes (`--ttl=30m` for longer); the first browser to open it
is the only one that can. If it fails with "Sharing isn't set up", tell the
user (Airside > Settings > Sharing) and fall back to plain `show`.
`share -t <id>` makes a link to the tab without a card, and `share ls` /
`share revoke <id>` list and end links.

The user may also take a tab themselves (they click in it, or press Pause):
it's theirs then. `ls` marks it "the user has it", and your input commands
(and `go`, `back`, `forward`) wait until they let you continue, saying "the
user is using this tab; wait or ask them". Wait, or ask them. `own`, `disown`,
`pause` and `continue` are the user's commands: run `continue` only when the
user tells you to go on.

## More

- **Your name:** set `AIRSIDE_PERSON=<name>` (environment variable) to a
  short name for yourself (`claude`, `pi`...). The user sees it (in its own
  colour) on the tabs you drive, `ls` marks the tabs you opened `(yours)`,
  and the same name keeps the same consistent hands.
- **Proxies:** only when the user asks for one. `proxy -t <id>` shows the
  tab's profile's proxy and where it exits (`--profile=<name>` for a
  profile; neither: the agents' profile); `proxy <url>`
  (`socks5://user:pass@host:port` or `http://...`) sets it, `proxy --off`
  removes it, `proxy --check` looks the exit up again. It works with tabs
  open: nothing goes on over the old route, and while the proxy can't be
  reached pages fail to load (never direct). The profile keeps its time zone
  and languages; `proxy` warns when the exit's differ. For a throwaway
  identity behind a proxy: `open <url> --fresh --proxy=<url>` (its time zone
  and language follow the exit; with `{session}` where the provider's
  sticky-session token goes, an exit whose device runs the same OS as this
  Mac is picked, up to a minute).
- **Screen sizes:** to test a site at another size (responsive layouts,
  mobile breakpoints), `viewport 390x844 -t <id>` resizes the tab's window
  so the page is that big (CSS px), a real resize the page sees as one;
  `viewport -t <id>` shows the size, `viewport --reset -t <id>` goes back.
  `open <url> --viewport=1024x768` opens at that size. It stays with the tab
  until reset or closed. Smaller than 500x288 or wider than the screen, a
  site could tell (it warns: fine for the user's own sites, not on sites
  that block bots); taller than the screen isn't possible (it says how tall
  the page got). It is still a desktop Chrome: no touch, no mobile user
  agent. If the user has the tab, their window sets the size until they let
  you continue.
- **Showing the tab:** `window -t <id>` shows it in a normal window, and
  `background -t <id>` sends it back.
