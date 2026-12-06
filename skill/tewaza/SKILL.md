---
name: tewaza
description: Use a real Chrome browser that looks and behaves like a person's to work with live websites - open pages, read them, click, type, scroll, fill and submit forms, upload files, answer dialogs and permission prompts, take screenshots, and hand a tab to the user when a person must act (sign-in, CAPTCHA, payment). Use for any task that needs a website, especially sites that block automated or headless browsers.
---

# Tewaza

Tewaza runs real Chrome tabs in the background on this Mac. To sites they are
an ordinary person's Chrome: input goes through a model of a human hand
(trackpad scrolls, mouse paths, typing rhythm), so sites that block automation
usually work. You drive it with one command:

```
TEWAZA={{TEWAZA_CLI}}
```

Run `"$TEWAZA" help` for every command and option. If a command exits with
status 69 ("server not running"), start it with `open "{{TEWAZA_APP}}"` and
retry after a few seconds.

## Workflow

1. **Open** a page. It becomes the current tab; later commands act on it.
   ```
   "$TEWAZA" open https://example.com --fresh
   ```
   `--fresh` starts a new session with its own empty profile (no cookies),
   deleted when you close it. Without `--fresh`, tabs share the named session
   (`--session=<name>`, default `cli`), which keeps its cookies and logins.
2. **Read** the page with `eval` (JavaScript in an isolated world the page
   can't see; the result prints as JSON):
   ```
   "$TEWAZA" eval 'document.title'
   "$TEWAZA" eval 'document.body.innerText.slice(0, 4000)'
   "$TEWAZA" eval '[...document.querySelectorAll("a")].map(a => [a.innerText.trim(), a.href]).slice(0, 50)'
   ```
   `eval` does not wait for promises. For async work, store the result and
   read it in a second call:
   `"$TEWAZA" eval 'fetch("/api").then(r => r.text()).then(t => window.__r = t); 0'`
   then `"$TEWAZA" eval 'window.__r'`.
3. **Act** like a person:
   ```
   "$TEWAZA" click 'css=button[type=submit]'
   "$TEWAZA" click 420,310                  # x,y in CSS px of the viewport
   "$TEWAZA" type 'hello@example.com'       # into whatever has focus
   "$TEWAZA" press Enter                    # Tab, Backspace, Meta+a, Shift+Tab ...
   "$TEWAZA" scroll 600                     # down; negative scrolls up
   "$TEWAZA" hover 'css=nav .menu'
   "$TEWAZA" drag 'css=#item' 'css=#bin'
   ```
   Click a field before typing into it. `"$TEWAZA" find '<css>'` says where an
   element is and whether it's in view; scroll to it first if it isn't.
4. **Look** when the text isn't enough: `"$TEWAZA" shot /tmp/page.png`, then
   view the image.
5. **Close** when done: `"$TEWAZA" close --session` (a `--fresh` session's
   profile is deleted with it).

## When the page asks something

- `"$TEWAZA" dialog` shows what the page is asking (alert, confirm, prompt,
  "Leave site?", a file chooser, a sign-in box, "Open app?"). Answer with
  `dialog accept [text]`, `dialog accept <file>...` for a file chooser,
  `dialog accept <user> <password>` for HTTP sign-in, or `dialog dismiss`.
  While a dialog blocks the page, input and `eval` fail with a `dialog` error:
  answer it first.
- `"$TEWAZA" permission` shows a permission prompt (location, camera,
  notifications...); answer `permission allow [--once]`, `block` or `dismiss`.
  Only allow what the task needs.
- `"$TEWAZA" popups` lists pop-ups Chrome blocked; `popups open <id>` opens one.

## When a person must act

Never try to solve CAPTCHAs or bot challenges, and never type the user's
passwords, payment details or one-time codes unless they gave them to you for
this. Hand the tab to the user instead:

```
"$TEWAZA" show "Please sign in, then press Done"
```

The tab appears on screen as a card; the command waits until they press Done
(exit 0) or dismiss it (exit 1). Then continue in the same tab: the session
keeps what they did.

## More

- **Several tasks at once:** give each its own `TEWAZA_PERSON=<name>`
  (environment variable). Each person has their own current tab and their own
  consistent hands.
- **Proxies:** `open <url> --fresh --proxy=socks5://user:pass@host:port` (or
  `http://...`). The session's time zone and language follow where the proxy
  exits. With `{session}` where the provider's sticky-session token goes, an
  exit whose device runs the same OS as this Mac is picked (takes up to a
  minute).
- **Showing the tab:** `"$TEWAZA" window` shows it in a normal window, and
  `background` sends it back.
