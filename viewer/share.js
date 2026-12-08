// A share link's page (docs/sharing.md): /s/<token> on the person's own
// hostname, through their relay. It hosts the tab viewer (viewer.js) the way
// Airside does, and adds what a phone needs: touches as clicks and scrolls
// (with a fling), a button for the keyboard, the page's prompts as sheets
// (answered through the stream's rpc, which the server limits to this tab's
// prompts), back and reload, and Done. Loaded before viewer.js.
'use strict';

(() => {
  const token = location.pathname.split('/')[2] || '';
  const scheme = location.protocol === 'https:' ? 'wss' : 'ws';
  window.airsideStreamUrl = `${scheme}://${location.host}/s/${token}/stream`;
  window.airsideStage = document.getElementById('stage');
  window.airsideTouch = true;
  // Chrome's smallest window (on a Mac): a phone gets one of its shape.
  window.airsideMinPane = {w: 500, h: 375};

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
    $('ended-text').textContent = endings[reason] || 'This link ended.';
    $('again').hidden = reason !== 'disconnected';
    $('ended').hidden = false;
  }

  $('again').addEventListener('click', () => location.reload());

  // ---- The bar ----------------------------------------------------------------

  $('done').addEventListener('click', () => {
    V().send({t: 'done'});
    end('done');
  });
  $('back').addEventListener('click', () => V().send({t: 'nav', e: 'back'}));
  $('reload').addEventListener('click', () => V().send({t: 'nav', e: 'reload'}));

  // The keyboard: the phone's comes up for the hidden field that takes keys
  // (only from a tap, so it's a button).
  const kbd = $('kbd');
  kbd.addEventListener('pointerdown', (e) => e.preventDefault());  // keep focus
  kbd.addEventListener('click', () => {
    const keys = V().keys;
    if (document.activeElement === keys) {
      keys.blur();
    } else {
      keys.focus({preventScroll: true});
    }
  });

  // Mobile keyboards send most keys as text (keyCode 229) with no key
  // events: those come here instead. A character stays in the field so
  // Backspace has something to delete.
  const sentinel = '\u200b';
  let lastKeyUnknown = false;
  function wireKeys(keys) {
    keys.addEventListener('focus', () => {
      kbd.classList.add('on');
      if (!keys.value) keys.value = sentinel;
    });
    keys.addEventListener('blur', () => kbd.classList.remove('on'));
    keys.addEventListener('keydown', (e) => {
      lastKeyUnknown = e.keyCode === 229 || e.key === 'Unidentified';
    }, true);
    keys.addEventListener('beforeinput', (e) => {
      if (!lastKeyUnknown || e.isComposing) return;
      const press = (key, text) => {
        V().send({t: 'key', e: 'down', key, text});
        V().send({t: 'key', e: 'up', key, text: ''});
      };
      if (e.inputType === 'insertText' && e.data) {
        V().send({t: 'key', e: 'down', text: e.data});
        V().send({t: 'key', e: 'up', text: e.data});
      } else if (e.inputType === 'deleteContentBackward') {
        press('Backspace', '');
      } else if (e.inputType === 'insertLineBreak' || e.inputType === 'insertParagraph') {
        press('Enter', '');
      } else {
        return;
      }
      e.preventDefault();
    });
    keys.addEventListener('input', () => {
      if (document.activeElement === keys && !keys.value) keys.value = sentinel;
    });
  }

  // The phone's keyboard takes room: the page is drawn above it.
  if (window.visualViewport) {
    const fit = () => {
      const covered = Math.max(0, innerHeight - visualViewport.height - visualViewport.offsetTop);
      window.airsideStage.style.bottom = `calc(52px + ${covered}px + env(safe-area-inset-bottom, 0px))`;
      $('bar').style.bottom = `${covered}px`;
      if (V()) V().layout();
    };
    visualViewport.addEventListener('resize', fit);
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

  // viewer.js runs after this: its field gets our handlers once it has run.
  const waitForViewer = setInterval(() => {
    if (V()) {
      clearInterval(waitForViewer);
      wireKeys(V().keys);
    }
  }, 20);
})();
