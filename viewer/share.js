// A share link's page (docs/sharing.md): /s/<token> on the person's own
// hostname, through their relay. It hosts the tab viewer (viewer.js) the way
// Airside does, and adds what a phone needs: touches as clicks and scrolls
// (with a fling), the phone's keyboard when a field has focus (and a button
// for it), the page's prompts as sheets (answered through the stream's rpc,
// which the server limits to this tab's prompts), back and reload, and
// Done. Loaded before viewer.js.
'use strict';

(() => {
  const token = location.pathname.split('/')[2] || '';
  const scheme = location.protocol === 'https:' ? 'wss' : 'ws';
  window.airsideStreamUrl = `${scheme}://${location.host}/s/${token}/stream`;
  window.airsideStage = document.getElementById('stage');
  window.airsideTouch = true;
  // Chrome's smallest window (on a Mac): a phone gets one of its shape.
  window.airsideMinPane = {w: 500, h: 375};
  // Far away: the stream may come gzipped.
  window.airsideCompress = true;

  const $ = (id) => document.getElementById(id);
  const skia = $('skia');
  const sheet = $('sheet');
  const V = () => window.airsideViewer;
  let ended = false;
  let shownPrompt = '';  // what the sheet shows: "<kind>:<id>"
  let nextRpc = 1;
  const replies = new Map();

  // ---- What the viewer says (as to Airside) ---------------------------------

  window.airsideHost = {
    postMessage(m) {
      switch (m.type) {
        case 'state':
          onState(m.state);
          break;
        case 'end':
          end(m.reason);
          break;
        case 'closed':
          if (!ended) end('disconnected');
          break;
        case 'copy':
          if (m.text && navigator.clipboard) {
            navigator.clipboard.writeText(m.text).catch(() => {});
          }
          break;
        case 'reply': {
          const done = replies.get(m.id);
          replies.delete(m.id);
          if (done) done(m);
          break;
        }
      }
    },
  };

  function rpc(method, params) {
    return new Promise((resolve) => {
      const id = nextRpc++;
      replies.set(id, resolve);
      V().send({t: 'rpc', id, method, params});
    });
  }

  function onState(state) {
    $('title').textContent = state.title || 'Airside';
    try {
      $('host').textContent = state.url ? new URL(state.url).host : '';
    } catch {
      $('host').textContent = '';
    }
    showPrompt(state);
    onFocus(state.focus || null);
  }

  const endings = {
    done: 'Done. You can close this page.',
    hidden: 'Done. You can close this page.',
    dismissed: 'This was dismissed. You can close this page.',
    expired: 'This link expired.',
    revoked: 'This link was turned off.',
    moved: 'This link was opened in another browser.',
    replaced: 'This link is open in another tab.',
    closed: 'The tab closed.',
    stopped: 'The server stopped.',
    disconnected: 'Disconnected.',
  };

  function end(reason) {
    if (ended) return;
    ended = true;
    sheet.hidden = true;
    if (V()) V().keys.blur();
    hideKeyboard();
    $('ended-text').textContent = endings[reason] || 'This link ended.';
    $('again').hidden = reason !== 'disconnected';
    $('ended').hidden = false;
  }

  $('again').addEventListener('click', () => location.reload());

  // A quiet page sends nothing for minutes: Cloudflare, between here and
  // the Mac, closes a WebSocket idle for about 100 s. The server ignores
  // these.
  setInterval(() => {
    if (!ended && V()) V().send({t: 'ping'});
  }, 30000);

  // ---- The bar ----------------------------------------------------------------

  $('done').addEventListener('click', () => {
    V().send({t: 'done'});
    end('done');
  });
  $('back').addEventListener('click', () => V().send({t: 'nav', e: 'back'}));
  $('reload').addEventListener('click', () => V().send({t: 'nav', e: 'reload'}));

  // ---- The phone's keyboard ------------------------------------------------------
  //
  // It comes up by itself when a tap focuses a field in the page (the
  // stream's state says which: state.focus, with its type and hints), with
  // the keys that field wants, and goes when focus leaves it. Two hidden
  // inputs take it in turn: a phone reads an input's type and hints when it
  // gets focus, so a new kind of field gets the other one, set up for it.
  // A tap focuses one at once (no keyboard yet: inputmode none), in the
  // tap's gesture, which phones need before a keyboard may come up.
  //
  // What the keyboard does to the input (letters, autocorrect and swipe
  // replacing words, predictions, emoji, an input method's composition,
  // Backspace) is sent as the difference from what was there: Backspaces
  // for what went, then what came. Keys that aren't text (Enter, arrows, a
  // hardware keyboard's shortcuts) go as keys.
  const kbd = $('kbd');
  const inputs = [$('type-a'), $('type-b')];
  let input = inputs[0];
  let focus = null;      // the page's focused field (state.focus), or null
  let fieldKey = '';     // the field `input` is set up for
  let tappedAt = 0;      // the last tap on the page
  let sent = '';         // what `input` held when it was last sent

  const typing = () => inputs.includes(document.activeElement);

  // The input set up for field `f` (null: plain text).
  function setUp(el, f) {
    const type = f ? f.type : 'text';
    const password = !!(f && f.password);
    el.type = password ? 'password' : 'text';
    const mode = f && f.inputmode ? f.inputmode
        : {email: 'email', url: 'url', tel: 'tel', search: 'search', number: 'decimal',
           date: 'numeric', time: 'numeric', month: 'numeric', week: 'numeric',
           'datetime-local': 'numeric'}[type] || 'text';
    el.inputMode = mode === 'none' ? 'text' : mode;
    el.enterKeyHint = f && f.enterkeyhint ? f.enterkeyhint
        : f && f.multiline ? 'enter' : type === 'search' ? 'search' : '';
    // What the field says, else what its type implies (no capitals or
    // corrections in an address or a password).
    const plain = password || ['email', 'url', 'tel', 'number'].includes(type);
    const capitalize = f && f.autocapitalize ? f.autocapitalize : plain ? 'none' : '';
    if (capitalize) el.setAttribute('autocapitalize', capitalize);
    else el.removeAttribute('autocapitalize');
    const correct = f && f.autocorrect !== undefined ? f.autocorrect : !plain;
    el.setAttribute('autocorrect', correct ? 'on' : 'off');
    el.spellcheck = f && f.spellcheck !== undefined ? f.spellcheck : !plain;
    el.value = '';
    sent = '';
  }

  // Its key: a field of another kind (or another field) starts afresh.
  function keyOf(f) {
    return f ? JSON.stringify(f) : '';
  }

  // A tap on the page: one of the inputs takes focus now, in the gesture,
  // with no keyboard yet; the stream says next if the tap focused a field.
  // `p`: where, CSS px in the page.
  function onTap(p) {
    tappedAt = performance.now();
    if (typing()) {
      // The caret may move: what the keyboard knows of the text goes.
      if (!composing) {
        input.value = '';
        sent = '';
      }
      return;
    }
    const b = focus && focus.bounds;
    if (b && p.x >= b.x && p.x < b.x + b.width && p.y >= b.y && p.y < b.y + b.height) {
      // The field that has focus already (its keyboard was put away): it
      // comes back now.
      setUp(input, focus);
      fieldKey = keyOf(focus);
    } else {
      setUp(input, null);
      input.inputMode = 'none';
      fieldKey = '';
    }
    input.focus({preventScroll: true});
  }

  // The page's focused field changed (state.focus).
  function onFocus(f) {
    const key = keyOf(f);
    if (key === keyOf(focus)) return;
    focus = f;
    if (!f) {
      // Focus left the field: the keyboard goes, as on a phone.
      if (typing()) hideKeyboard();
      fitKeyboard();
      return;
    }
    // Only for a person's tap (or with the keyboard up already): a field
    // the agent or the page focused doesn't bring it up by itself.
    const up = typing() && input.inputMode !== 'none';
    if (!up && !(typing() && performance.now() - tappedAt < 5000)) return;
    const {bounds, ...kind} = f;
    const {bounds: lastBounds, ...lastKind} = fieldKey ? JSON.parse(fieldKey) : {};
    if (up && JSON.stringify(kind) === JSON.stringify(lastKind)) {
      // Another field of the same kind: the same keys, afresh.
      if (!composing) {
        input.value = '';
        sent = '';
      }
    } else {
      // Focus moving from one input to the other brings the keyboard up
      // with the field's keys (a phone allows it, focus being in an input
      // already).
      const next = inputs[inputs[0] === input ? 1 : 0];
      setUp(next, f);
      input = next;
      next.focus({preventScroll: true});
    }
    fieldKey = key;
    fitKeyboard();
  }

  function hideKeyboard() {
    for (const el of inputs) el.blur();
    fieldKey = '';
  }

  // The button: the keyboard for the focused field (or plain text), or
  // away.
  kbd.addEventListener('pointerdown', (e) => e.preventDefault());  // keep focus
  kbd.addEventListener('click', () => {
    if (typing() && input.inputMode !== 'none') {
      hideKeyboard();
      return;
    }
    const next = inputs[inputs[0] === input ? 1 : 0];
    setUp(next, focus);
    input = next;
    fieldKey = keyOf(focus);
    next.focus({preventScroll: true});
  });

  function key(name, text = '') {
    V().send({t: 'key', e: 'down', key: name, text});
    V().send({t: 'key', e: 'up', key: name, text: ''});
  }

  // Text as a person types it: a US key per character where there is one
  // (so the page sees real keys), the rest as typed by an input method.
  function typeText(text) {
    if (!text) return;
    if (text.length > 32) {
      V().send({t: 'key', e: 'down', text});
      V().send({t: 'key', e: 'up', text});
      return;
    }
    let other = '';
    const flush = () => {
      if (!other) return;
      V().send({t: 'key', e: 'down', text: other});
      V().send({t: 'key', e: 'up', text: other});
      other = '';
    };
    for (const c of text) {
      if (c >= ' ' && c <= '~') {
        flush();
        key(c, c);
      } else if (c === '\n') {
        flush();
        key('Enter');
      } else {
        other += c;
      }
    }
    flush();
  }

  // Characters as people see them (an emoji with its modifiers is one):
  // what one Backspace deletes.
  const segmenter = window.Intl && Intl.Segmenter ? new Intl.Segmenter() : null;
  function characters(text) {
    return segmenter ? [...segmenter.segment(text)].map((s) => s.segment) : [...text];
  }

  // Sends what changed in the input since the last time.
  function sendChange() {
    const now = input.value;
    if (now === sent) return;
    // The common start, on a character's boundary.
    let same = 0;
    const max = Math.min(now.length, sent.length);
    while (same < max && now[same] === sent[same]) same++;
    let at = 0;
    for (const c of characters(sent)) {
      if (at + c.length > same) break;
      at += c.length;
    }
    const gone = characters(sent.slice(at)).length;
    for (let i = 0; i < gone; i++) key('Backspace');
    typeText(now.slice(at));
    sent = now;
  }

  let composing = false;
  const special = new Set(['Enter', 'Tab', 'Escape', 'ArrowLeft', 'ArrowRight', 'ArrowUp',
    'ArrowDown', 'Home', 'End', 'PageUp', 'PageDown', 'Delete', 'Shift', 'Control', 'Alt',
    'Meta', 'CapsLock']);
  for (const el of inputs) {
    el.addEventListener('keydown', (e) => {
      if (e.isComposing || composing || e.keyCode === 229 ||
          e.key === 'Unidentified' || e.key === 'Process') {
        return;  // the input event says what it did
      }
      if (e.key === 'Backspace') {
        // Nothing to delete here: the page's field still has its text.
        if (!el.value || (el.selectionStart === 0 && el.selectionEnd === 0)) {
          e.preventDefault();
          key('Backspace');
        }
        return;
      }
      const shortcut = (e.metaKey || e.ctrlKey) && e.key.toLowerCase() !== 'v';
      if (!special.has(e.key) && !shortcut && !/^F\d+$/.test(e.key)) return;
      e.preventDefault();
      V().send({t: 'key', e: 'down', key: e.key, text: ''});
      if (e.key === 'Enter') {
        // A new line, or the form sent: the keyboard starts afresh.
        el.value = '';
        sent = '';
      }
    });
    el.addEventListener('keyup', (e) => {
      if (e.isComposing || composing || e.keyCode === 229 || e.key === 'Backspace') return;
      const shortcut = (e.metaKey || e.ctrlKey) && e.key.toLowerCase() !== 'v';
      if (!special.has(e.key) && !shortcut && !/^F\d+$/.test(e.key)) return;
      e.preventDefault();
      V().send({t: 'key', e: 'up', key: e.key, text: ''});
    });
    el.addEventListener('compositionstart', () => composing = true);
    el.addEventListener('compositionend', () => {
      composing = false;
      sendChange();
    });
    // Each change as it happens, an input method's composition too (the
    // page shows it as it's typed; its conversion replaces it).
    el.addEventListener('input', sendChange);
    el.addEventListener('paste', (e) => {
      const text = e.clipboardData && e.clipboardData.getData('text/plain');
      if (!text) return;
      e.preventDefault();
      V().send({t: 'paste', text});
    });
    el.addEventListener('focus', () => {
      kbd.classList.toggle('on', el.inputMode !== 'none');
      fitKeyboard();
    });
    el.addEventListener('blur', () => {
      kbd.classList.remove('on');
      setTimeout(fitKeyboard, 0);
    });
  }

  // The phone's keyboard covers the bottom of the screen: the bar goes
  // above it, and the page moves up (on this screen only: its size stays)
  // so the field is in sight.
  function fitKeyboard() {
    const vv = window.visualViewport;
    if (!vv || !V()) return;
    const covered = Math.max(0, innerHeight - vv.height - vv.offsetTop);
    $('bar').style.bottom = `${covered}px`;
    let shift = 0;
    if (covered > 0 && typing() && focus && focus.bounds) {
      const r = V().pageRect(focus.bounds);
      const top = vv.offsetTop + 8;
      const bottom = vv.offsetTop + vv.height - 52 - 8;
      if (r.bottom > bottom) shift = bottom - r.bottom;
      if (r.top + shift < top) shift = Math.min(0, top - r.top);
    }
    V().setShift(Math.round(shift));
  }
  if (window.visualViewport) {
    visualViewport.addEventListener('resize', fitKeyboard);
    visualViewport.addEventListener('scroll', fitKeyboard);
  }

  // ---- Touch: a tap clicks, a drag scrolls (and flings) ------------------------

  let touch = null;
  let fling = 0;

  function stopFling() {
    cancelAnimationFrame(fling);
    fling = 0;
  }

  skia.addEventListener('touchstart', (e) => {
    stopFling();
    if (e.touches.length !== 1) {
      touch = null;
      return;
    }
    e.preventDefault();
    const t = e.touches[0];
    const now = performance.now();
    touch = {x0: t.clientX, y0: t.clientY, x: t.clientX, y: t.clientY,
             moved: false, vx: 0, vy: 0, at: now};
  }, {passive: false});

  skia.addEventListener('touchmove', (e) => {
    if (!touch || e.touches.length !== 1) return;
    e.preventDefault();
    const t = e.touches[0];
    if (!touch.moved && Math.hypot(t.clientX - touch.x0, t.clientY - touch.y0) < 8) {
      return;
    }
    touch.moved = true;
    const dx = touch.x - t.clientX, dy = touch.y - t.clientY;
    const now = performance.now();
    const dt = Math.max(1, now - touch.at);
    // px per ms, smoothed.
    touch.vx = 0.8 * (dx / dt) + 0.2 * touch.vx;
    touch.vy = 0.8 * (dy / dt) + 0.2 * touch.vy;
    touch.x = t.clientX;
    touch.y = t.clientY;
    touch.at = now;
    V().wheelAt({clientX: t.clientX, clientY: t.clientY}, dx, dy);
  }, {passive: false});

  skia.addEventListener('touchend', (e) => {
    if (!touch) return;
    e.preventDefault();
    const done = touch;
    touch = null;
    if (!done.moved) {
      // A tap: a click where it was.
      const p = V().pagePoint({clientX: done.x0, clientY: done.y0});
      onTap(p);
      V().send({t: 'mouse', e: 'move', x: p.x, y: p.y});
      V().send({t: 'mouse', e: 'down', x: p.x, y: p.y, b: 0, n: 1});
      V().send({t: 'mouse', e: 'up', x: p.x, y: p.y, b: 0, n: 1});
      return;
    }
    // A fling: the scroll goes on, slowing down.
    let vx = done.vx, vy = done.vy;
    if (performance.now() - done.at > 80 || Math.hypot(vx, vy) < 0.3) return;
    let last = performance.now();
    const step = () => {
      const now = performance.now();
      const dt = now - last;
      last = now;
      const decay = Math.pow(0.996, dt);
      vx *= decay;
      vy *= decay;
      if (Math.hypot(vx, vy) < 0.05) {
        fling = 0;
        return;
      }
      V().wheelAt({clientX: done.x, clientY: done.y}, vx * dt, vy * dt);
      fling = requestAnimationFrame(step);
    };
    fling = requestAnimationFrame(step);
  }, {passive: false});

  skia.addEventListener('touchcancel', () => {
    touch = null;
  });

  // ---- The page's prompts ------------------------------------------------------

  function button(text, main, onClick) {
    const b = document.createElement('button');
    b.textContent = text;
    if (main) b.className = 'main';
    b.addEventListener('click', onClick);
    return b;
  }

  function element(tag, text, className) {
    const e = document.createElement(tag);
    if (text) e.textContent = text;
    if (className) e.className = className;
    return e;
  }

  function open(key, children) {
    shownPrompt = key;
    sheet.replaceChildren(...children);
    sheet.hidden = false;
  }

  function close() {
    shownPrompt = '';
    sheet.hidden = true;
    sheet.replaceChildren();
  }

  function answer(method, params) {
    close();
    rpc(method, params);
  }

  function showPrompt(state) {
    const dialog = state.dialog;
    const permission = state.permission_prompt;
    const menu = state.menu;
    const key = dialog ? `dialog:${dialog.id}` : permission ? `permission:${permission.id}`
              : menu ? `menu:${menu.id}` : '';
    if (key === shownPrompt) return;
    if (!key) {
      close();
      return;
    }
    if (dialog) showDialog(dialog, key);
    else if (permission) showPermission(permission, key);
    else showMenu(menu, key);
  }

  function showDialog(d, key) {
    const children = [element('h2', d.title || 'This page says')];
    if (d.message) children.push(element('p', d.message));
    const fields = {};
    if (d.kind === 'prompt') {
      fields.text = element('input');
      fields.text.value = d.default || '';
      children.push(fields.text);
    }
    if (d.kind === 'passkey' && d.accounts?.length) {
      fields.text = element('select');
      fields.text.setAttribute('aria-label', 'Passkey account');
      for (const name of d.accounts) fields.text.add(new Option(name || 'Unnamed account', name));
      children.push(fields.text);
    }
    if (d.kind === 'auth') {
      fields.username = element('input');
      fields.username.placeholder = 'Username';
      fields.username.autocomplete = 'username';
      fields.password = element('input');
      fields.password.type = 'password';
      fields.password.placeholder = 'Password';
      fields.password.autocomplete = 'current-password';
      children.push(fields.username, fields.password);
    }
    const buttons = element('div', '', 'buttons');
    const send = (accept) => {
      const params = {id: d.id, accept};
      if (accept && fields.text) params.text = fields.text.value;
      if (accept && fields.username) {
        params.username = fields.username.value;
        params.password = fields.password.value;
      }
      answer('tab.dialog', params);
    };
    if (d.kind === 'file' || d.kind === 'upload') {
      children.push(element('p', "Choosing files works only on the computer it runs on."));
      buttons.append(button(d.cancel || 'Cancel', true, () => send(false)));
    } else {
      if (d.cancel) buttons.append(button(d.cancel, d.default_button === 'cancel', () => send(false)));
      buttons.append(button(d.accept || 'OK', d.default_button !== 'cancel', () => send(true)));
    }
    children.push(buttons);
    open(key, children);
    if (fields.text) fields.text.focus();
    else if (fields.username) fields.username.focus();
  }

  function showPermission(p, key) {
    const children = [element('h2', p.title || 'This site wants to')];
    for (const r of p.requests || []) children.push(element('p', r));
    const buttons = element('div', '', 'buttons');
    const decide = (decision) => answer('tab.permission', {id: p.id, decision});
    buttons.append(button(p.block || 'Block', false, () => decide('block')));
    if (p.allow_once) buttons.append(button(p.allow_once, false, () => decide('allow_once')));
    buttons.append(button(p.allow || 'Allow', true, () => decide('allow')));
    children.push(buttons);
    open(key, children);
  }

  function showMenu(m, key) {
    const children = [];
    (m.items || []).forEach((item, index) => {
      if (item.type === 'separator') return;
      if (item.type === 'group') {
        children.push(element('div', item.label, 'group'));
        return;
      }
      if (item.type === 'submenu') return;
      const b = button(item.label.trim() || ' ', false,
                       () => answer('tab.menu', {id: m.id, index}));
      b.classList.add('item');
      if (item.checked || index === m.selected) b.classList.add('checked');
      b.disabled = item.enabled === false;
      children.push(b);
    });
    const buttons = element('div', '', 'buttons');
    buttons.append(button('Cancel', false, () => answer('tab.menu', {id: m.id, dismiss: true})));
    children.push(buttons);
    open(key, children);
  }
})();
