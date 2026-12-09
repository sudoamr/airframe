// The tab viewer, /viewer/<tab> (docs/streaming.md, "The viewer"): a tab's
// Skia stream from /stream/<tab>, replayed with the server's own Skia in
// WebAssembly (wasm/viewer.cc), and the person's mouse, wheel, keys, text
// and pastes sent back (server/tab_stream.h has the messages).
//
// Two canvases: the Skia canvas (WebGL 2) on top, and under it a 2D canvas
// with the pixel regions (video, canvas, WebGL: the layers Skia doesn't
// draw), which the frame capture sends as JPEGs and the Skia canvas leaves
// transparent.
//
// ?format=jpeg shows today's JPEG frames instead (to compare); ?stats=1
// shows bytes, messages and the delay from a key to the change on screen;
// ?client=<id> says whose viewer it is (an /events client: Airside).
//
// In Airside's tab window (a WKWebView with a "airside" script
// message handler) the window draws the agent's hand, the bar and the
// prompts itself: the page tells it the tab's state ({type: "state",
// state, k, ox, oy}, the 'S' message, with where the page is drawn: k
// window px per page CSS px from ox, oy; {type: "layout", k, ox, oy} when
// that alone changes), the hand ({type: "hand", x, y, pressed}, in
// this page's CSS px), when the page is first on screen ({type: "drawn"}),
// and when the stream ends ({type: "end", reason}, then {type: "closed"}).
// The window sends the toolbar's messages with airsideSend({t: "nav", ...}).
// With ?defer the page loads without a tab, and airsideOpen(tab, client)
// starts it: Airside keeps one ready for the next tab it shows.
//
// A share link's page (share.html, share.js) hosts it in a browser: it sets
// window.airsideHost (the same messages as Airside's handler),
// airsideStreamUrl (its stream), airsideStage (the element the page is
// drawn in: the rest of the window is its bar), airsideTouch (it turns
// touches into clicks and scrolls itself, with window.airsideViewer),
// airsideEarlySocket ({ws, messages}: the stream, opened before this
// loaded), airsideWasmUrl (where Skia's wasm is) and airsideCompress (the
// stream may come gzipped: it's far away).
'use strict';

(() => {
  const query = new URLSearchParams(location.search);
  // ?defer: loads without a tab; airsideOpen(tab, client) starts it (Airside
  // keeps one ready, so a tab it switches to needn't wait for this page and
  // Skia to load).
  const deferred = query.has('defer');
  let tab = deferred ? '' : decodeURIComponent(location.pathname.split('/').pop());
  let client = query.get('client') || undefined;
  const jpegMode = query.get('format') === 'jpeg';
  const skiaCanvas = document.getElementById('skia');
  const pixelCanvas = document.getElementById('pixels');
  const pixels = pixelCanvas.getContext('2d');
  const keys = document.getElementById('keys');
  const hand = document.getElementById('hand');
  const note = document.getElementById('note');
  const statsBox = document.getElementById('stats');
  // Airside, when it hosts this page, or a share link's page.
  const host = window.airsideHost || (window.webkit &&
      window.webkit.messageHandlers && window.webkit.messageHandlers.airside);
  const stage = window.airsideStage || null;
  // Where the page may be drawn, CSS px in the window.
  const stageBox = () => stage ? stage.getBoundingClientRect()
                               : {left: 0, top: 0, width: innerWidth, height: innerHeight};
  const tell = (message) => host && host.postMessage(message);

  let M = null;  // the WebAssembly Skia
  let ws = null;
  // The stream's viewport (device px) and its device px per CSS px.
  let width = 0, height = 0, scale = 1;
  // Canvas px per stream device px, and where the page is drawn (CSS px
  // from the top left): scaled to fit, centred, the page's background
  // around it.
  let fit = 1;
  let offsetX = 0, offsetY = 0;
  // The host page moves the page up by this much (CSS px) to keep a field
  // above the phone's keyboard; the page's size stays.
  let shiftY = 0;
  let dirty = false;

  // ---- Stats (window.airsideStats; ?stats=1 shows them) -------------------

  const stats = {
    bytes: 0, messages: 0, draws: 0, regionBytes: 0,
    // Key to change: sent → the first message with a change → drawn (ms).
    keyToMessage: [], keyToDraw: [],
    // Wheel to the server's scroll arriving (ms); the local one is drawn
    // on the next frame.
    wheelToServer: [],
    reset() {
      this.bytes = this.messages = this.draws = this.regionBytes = this.bad = 0;
      this.records = {};
      this.badImages = [];
      this.drawMs = this.applyMs = 0;
      this.keyToMessage = []; this.keyToDraw = []; this.wheelToServer = [];
      this.since = performance.now();
    },
  };
  stats.reset();
  window.airsideStats = stats;
  // For tests: the layers as the wasm has them.
  window.airsideDebug = () => {
    const at = M._tw_debug();
    let end = at;
    while (M.HEAPU8[end]) end++;
    return new TextDecoder().decode(M.HEAPU8.subarray(at, end));
  };
  window.airsideSkip = (id) => {
    M._tw_debug_skip(id);
    dirty = true;
  };
  let keySent = 0;      // when the last key went, waiting for its change
  let keyArrived = 0;   // when its change came, waiting to be drawn
  let wheelSent = 0;

  function noteKeyChange() {
    if (keySent && !keyArrived) {
      keyArrived = performance.now();
      stats.keyToMessage.push(keyArrived - keySent);
    }
  }

  function noteDrawn() {
    if (keyArrived) {
      stats.keyToDraw.push(performance.now() - keySent);
      keySent = keyArrived = 0;
    }
  }

  if (query.get('stats')) {
    statsBox.style.display = 'block';
    setInterval(() => {
      const s = (performance.now() - stats.since) / 1000;
      const median = (a) => a.length ? [...a].sort((x, y) => x - y)[a.length >> 1].toFixed(0) : '–';
      statsBox.textContent =
          `${jpegMode ? 'JPEG' : 'Skia'} ${width}×${height}\n` +
          `${(stats.bytes / s / 1024).toFixed(1)} KB/s, ${(stats.messages / s).toFixed(0)} msg/s\n` +
          `${(stats.draws / s).toFixed(0)} draws/s\n` +
          `key→message ${median(stats.keyToMessage)} ms, →drawn ${median(stats.keyToDraw)} ms`;
    }, 500);
  }

  // ---- The socket -----------------------------------------------------------

  function send(message) {
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify(message));
    }
  }

  window.airsideSend = send;

  function connect() {
    const scheme = location.protocol === 'https:' ? 'wss' : 'ws';
    // /stream/<tab> beside /viewer/<tab>, under whatever prefix the page
    // was served from.
    const base = location.pathname.replace(/\/viewer\/[^/]*$/, '');
    // The host page may have opened it already, to save the time this
    // took to load.
    const early = window.airsideEarlySocket;
    window.airsideEarlySocket = null;
    ws = early ? early.ws : new WebSocket(window.airsideStreamUrl ||
        `${scheme}://${location.host}${base}/stream/${encodeURIComponent(tab)}`);
    ws.binaryType = 'arraybuffer';
    ws.onopen = () => {
      note.style.display = 'none';
      sentRegions = '';
      // Whose viewer it is: the client in the page's query (Airside's
      // /events id), else a client of its own.
      send({t: 'hello', format: jpegMode ? 'frames' : 'skia', jpeg: 80,
            window: 4, binary: true, client,
            kind: 'viewer', name: 'Viewer',
            compress: window.airsideCompress && window.DecompressionStream ? 'gzip' : undefined});
      // A viewer not on screen yet has no pane (a host's window may still
      // be at a stand-in size): its size goes once it shows.
      if (!document.hidden) sendSize();
    };
    ws.onclose = () => {
      note.textContent = 'The tab closed.';
      note.style.display = 'block';
      tell({type: 'closed'});
    };
    ws.onmessage = onMessage;
    if (early) {
      for (const e of early.messages) onMessage(e);
      if (ws.readyState === WebSocket.OPEN) ws.onopen();
      else if (ws.readyState !== WebSocket.CONNECTING) ws.onclose();
    }
  }

  // Messages are handled in order; a gzipped one ('Z') holds the ones
  // after it while it inflates.
  const inbox = [];
  let inboxBusy = false;

  function onMessage(e) {
    if (typeof e.data !== 'string') {
      stats.bytes += e.data.byteLength;
      stats.messages++;
    }
    inbox.push(e.data);
    if (!inboxBusy) drainInbox();
  }

  async function drainInbox() {
    inboxBusy = true;
    while (inbox.length) {
      let data = inbox.shift();
      if (typeof data !== 'string' && new Uint8Array(data, 0, 1)[0] === 0x5a) {
        try {
          data = await new Response(new Blob([new Uint8Array(data, 1)]).stream()
              .pipeThrough(new DecompressionStream('gzip'))).arrayBuffer();
        } catch {
          stats.bad++;
          continue;
        }
      }
      if (typeof data === 'string') {
        onText(data);
      } else {
        onBinary(new Uint8Array(data));
      }
    }
    inboxBusy = false;
  }

  function onBinary(bytes) {
    switch (bytes[0]) {
      case 0x4b:  // K: a Skia stream message
        if (keySent && records(bytes.subarray(1)).some((r) => r.type === 4)) {
          noteKeyChange();
        }
        queue.push(bytes.subarray(1));
        pump();
        break;
      case 0x50:  // P: pixel regions
        stats.regionBytes += bytes.length;
        onRegionPixels(bytes);
        break;
      case 0x4a:  // J: a JPEG frame (?format=jpeg)
        noteKeyChange();
        onJpegFrame(bytes);
        break;
    }
  }

  function onText(text) {
    const json = JSON.parse(text.slice(1));
    switch (text[0]) {
      case 'S':
        if (json.title) document.title = json.title;
        // Around the page (when it doesn't fill the pane): its own color.
        document.documentElement.style.background = json.background || '#fff';
        // JPEG frames don't say it; the Skia stream does.
        if (jpegMode && json.scale) scale = json.scale;
        // k: window px per page CSS px, and ox, oy: where the page is
        // (menus open where they are).
        tell({type: 'state', state: json, k: fit * scale / devicePixelRatio,
              ox: offsetX, oy: offsetY});
        break;
      case 'E':
        tell({type: 'end', reason: json.reason});
        break;
      case 'R':
        // An rpc's reply (a share link's page answers prompts with them).
        tell({type: 'reply', id: json.id, result: json.result, error: json.error});
        break;
      case 'B':
        // The person copied in the page: their own clipboard gets it.
        if (host) {
          tell({type: 'copy', text: json.text, html: json.html, png: json.png});
        } else if (json.text && navigator.clipboard) {
          navigator.clipboard.writeText(json.text).catch(() => {});
        }
        break;
      case 'C':
        skiaCanvas.style.cursor = json.cursor || 'default';
        break;
      case 'H': {
        // The agent's hand, CSS px in the page.
        const k = fit * scale / devicePixelRatio;
        const x = offsetX + json.x * k, y = offsetY + json.y * k;
        if (host) {
          tell({type: 'hand', x, y, pressed: !!json.pressed});
          break;
        }
        hand.style.display = 'block';
        hand.style.left = `${x}px`;
        hand.style.top = `${y}px`;
        hand.classList.toggle('pressed', !!json.pressed);
        clearTimeout(onText.handTimer);
        onText.handTimer = setTimeout(() => hand.style.display = 'none', 1500);
        break;
      }
    }
  }

  // ---- Skia messages ----------------------------------------------------------

  // Messages wait here while their images decode: applied in order.
  const queue = [];
  let pumping = false;

  function u32(bytes, at) {
    return (bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16 | bytes[at + 3] << 24) >>> 0;
  }

  // The message's records as {type, at, length} (at: the payload).
  function records(message) {
    const out = [];
    const count = u32(message, 52);
    let at = 56;
    for (let i = 0; i < count && at + 8 <= message.length; i++) {
      const type = message[at] | message[at + 1] << 8;
      const length = u32(message, at + 4);
      out.push({type, at: at + 8, length});
      at += 8 + length;
    }
    return out;
  }

  // The image's type from its first bytes: WebKit decodes a WebP only from
  // a Blob that says it is one.
  function imageType(b) {
    const ascii = (at, text) => [...text].every((c, i) => b[at + i] === c.charCodeAt(0));
    if (b[0] === 0x89 && ascii(1, 'PNG')) return 'image/png';
    if (b[0] === 0xff && b[1] === 0xd8) return 'image/jpeg';
    if (ascii(0, 'GIF8')) return 'image/gif';
    if (ascii(0, 'RIFF') && ascii(8, 'WEBP')) return 'image/webp';
    if (ascii(4, 'ftypavif') || ascii(4, 'ftypavis')) return 'image/avif';
    if (ascii(0, 'BM')) return 'image/bmp';
    if (b[0] === 0 && b[1] === 0 && b[2] === 1 && b[3] === 0) return 'image/x-icon';
    if (ascii(0, '<')) return 'image/svg+xml';
    return '';
  }

  // Browsers without imageOrientation: 'none' (older WebKit) refuse the
  // option; they orient by EXIF ('from-image'), which only rotated photos
  // show.
  let orientationNone = true;
  async function decodeImage(blob) {
    if (orientationNone) {
      try {
        return await createImageBitmap(blob, {
          imageOrientation: 'none', premultiplyAlpha: 'none',
        });
      } catch (e) {
        if (!(e instanceof TypeError)) throw e;
        orientationNone = false;
      }
    }
    return createImageBitmap(blob, {premultiplyAlpha: 'none'});
  }

  // An image record's bytes, decoded by the browser (its own codecs, with
  // the image's color profile; no EXIF rotation: the pictures orient
  // images themselves), into the wasm as RGBA.
  async function addImage(message, record) {
    const idLow = u32(message, record.at);
    const idHigh = u32(message, record.at + 4);
    const bytes = message.slice(record.at + 20, record.at + record.length);
    let bitmap;
    try {
      bitmap = await decodeImage(new Blob([bytes], {type: imageType(bytes)}));
    } catch {
      console.warn('image', idHigh.toString(16), idLow.toString(16), "didn't decode");
      stats.badImages.push(new TextDecoder().decode(bytes.slice(0, 64)));
      return;
    }
    const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);
    const context = canvas.getContext('2d', {willReadFrequently: true});
    context.drawImage(bitmap, 0, 0);
    const rgba = context.getImageData(0, 0, bitmap.width, bitmap.height).data;
    const at = M._malloc(rgba.length);
    M.HEAPU8.set(rgba, at);
    M._tw_add_image(idLow, idHigh, bitmap.width, bitmap.height, at);
    M._free(at);
    bitmap.close();
  }

  async function pump() {
    // Skia may still be loading: start() pumps once it has.
    if (pumping || !M) return;
    pumping = true;
    while (queue.length) {
      const message = queue.shift();
      const list = records(message);
      const snapshot = (message[6] & 1) !== 0;
      if (snapshot) {
        M._tw_drop_images_except(0, 0);  // the snapshot has all it needs
      }
      const images = list.filter((r) => r.type === 2);
      if (images.length) {
        await Promise.all(images.map((r) => addImage(message, r)));
      }
      const at = M._malloc(message.length);
      M.HEAPU8.set(message, at);
      const t = performance.now();
      if (!M._tw_apply(at, message.length)) stats.bad++;
      stats.applyMs += performance.now() - t;
      M._free(at);
      for (const r of list) stats.records[r.type] = (stats.records[r.type] || 0) + 1;
      send({t: 'ack'});
      if (wheelSent && list.some((r) => r.type === 6)) {
        stats.wheelToServer.push(performance.now() - wheelSent);
        wheelSent = 0;
      }
      afterApply();
      dirty = true;
    }
    pumping = false;
    // Now, not at the next frame: the canvas shows it at the next one
    // anyway, and this saves up to a frame of delay.
    draw();
  }

  function afterApply() {
    const w = M._tw_width(), h = M._tw_height();
    scale = M._tw_scale() || 1;
    if (w !== width || h !== height) {
      width = w;
      height = h;
      layout();
    }
    sendRegions();
  }

  // ---- Pixel regions ---------------------------------------------------------

  let sentRegions = '';
  let regionsTimer = 0;
  const regionsOut = {at: 0};

  // Tells the server which rects to fill from the frame capture (at most
  // ~30 times a second: a scrolling video moves them every frame).
  function sendRegions(fresh) {
    if (regionsTimer && !fresh) return;
    regionsTimer = setTimeout(() => {
      regionsTimer = 0;
      if (!regionsOut.at) regionsOut.at = M._malloc(16 * 16);
      const n = Math.min(16, M._tw_regions(regionsOut.at, 16));
      const f = new Float32Array(M.HEAPF32.buffer, regionsOut.at, n * 4);
      const rects = [];
      for (let i = 0; i < n; i++) {
        const x = Math.floor(f[4 * i]), y = Math.floor(f[4 * i + 1]);
        rects.push([x, y, Math.ceil(f[4 * i] + f[4 * i + 2]) - x,
                    Math.ceil(f[4 * i + 1] + f[4 * i + 3]) - y]);
      }
      const json = JSON.stringify(rects);
      if (json !== sentRegions || fresh) {
        sentRegions = json;
        send({t: 'regions', rects, fresh: !!fresh});
      }
    }, fresh ? 0 : 33);
  }

  // Region pixels decode one message at a time, in order.
  let regionChain = Promise.resolve();

  function onRegionPixels(bytes) {
    regionChain = regionChain.then(async () => {
      const count = u32(bytes, 9);
      let at = 13;
      const draws = [];
      for (let i = 0; i < count; i++) {
        const x = u32(bytes, at) | 0, y = u32(bytes, at + 4) | 0;
        const w = u32(bytes, at + 8), h = u32(bytes, at + 12);
        const length = u32(bytes, at + 16);
        const jpeg = bytes.slice(at + 20, at + 20 + length);
        at += 20 + length;
        draws.push(createImageBitmap(new Blob([jpeg], {type: 'image/jpeg'}))
            .then((bitmap) => ({bitmap, x, y, w, h})));
      }
      for (const d of await Promise.all(draws)) {
        pixels.drawImage(d.bitmap, d.x * fit, d.y * fit, d.w * fit, d.h * fit);
        d.bitmap.close();
      }
      send({t: 'ack', regions: true});
    }).catch(() => send({t: 'ack', regions: true}));
  }

  // ?format=jpeg: today's frames, the changed rect as a JPEG.
  function onJpegFrame(bytes) {
    regionChain = regionChain.then(async () => {
      const fw = u32(bytes, 1), fh = u32(bytes, 5);
      const x = u32(bytes, 9), y = u32(bytes, 13), w = u32(bytes, 17), h = u32(bytes, 21);
      const bitmap = await createImageBitmap(
          new Blob([bytes.slice(25)], {type: 'image/jpeg'}));
      if (fw !== width || fh !== height) {
        width = fw;
        height = fh;
        layout();
      }
      pixels.drawImage(bitmap, x * fit, y * fit, w * fit, h * fit);
      bitmap.close();
      stats.draws++;
      send({t: 'ack'});
      requestAnimationFrame(noteDrawn);
      if (!toldDrawn) {
        toldDrawn = true;
        requestAnimationFrame(() => tell({type: 'drawn'}));
      }
    }).catch(() => send({t: 'ack'}));
  }

  // ---- Drawing --------------------------------------------------------------

  function layout() {
    const dpr = devicePixelRatio || 1;
    const box = stageBox();
    const vw = Math.max(1, Math.round(box.width * dpr));
    const vh = Math.max(1, Math.round(box.height * dpr));
    // The page scaled to fit the pane, in its middle: the canvases are
    // just the page (device px).
    fit = width ? Math.min(vw / width, vh / height) : 1;
    const cw = width ? Math.max(1, Math.min(vw, Math.round(width * fit))) : vw;
    const ch = width ? Math.max(1, Math.min(vh, Math.round(height * fit))) : vh;
    offsetX = box.left + Math.floor((vw - cw) / 2) / dpr;
    offsetY = box.top + Math.floor((vh - ch) / 2) / dpr + shiftY;
    for (const canvas of [skiaCanvas, pixelCanvas]) {
      if (canvas.width !== cw || canvas.height !== ch) {
        canvas.width = cw;
        canvas.height = ch;
      }
      canvas.style.left = `${offsetX}px`;
      canvas.style.top = `${offsetY}px`;
      canvas.style.width = `${cw / dpr}px`;
      canvas.style.height = `${ch / dpr}px`;
    }
    if (M && !jpegMode) {
      M._tw_resize(cw, ch);
      sendRegions(true);  // the pixel canvas was cleared: all again
    }
    dirty = true;
    tell({type: 'layout', k: fit * scale / dpr, ox: offsetX, oy: offsetY});
  }

  let lastWheel = 0;

  function frame() {
    requestAnimationFrame(frame);
    // A local scroll the server didn't follow (the page stopped it).
    if (lastWheel && performance.now() - lastWheel > 600) {
      lastWheel = 0;
      if (M._tw_scroll_settle()) dirty = true;
    }
    flushMove();
    draw();
  }

  let toldDrawn = false;

  function draw() {
    if (!dirty || jpegMode || !M) return;
    dirty = false;
    const t = performance.now();
    M._tw_draw(fit);
    stats.drawMs += performance.now() - t;
    stats.draws++;
    // The page's first frame on screen (ms since the page started loading).
    if (width && !stats.firstFrameAt) stats.firstFrameAt = performance.now();
    // The host takes its stand-in for the page away once this is on screen.
    if (width && !toldDrawn) {
      toldDrawn = true;
      requestAnimationFrame(() => tell({type: 'drawn'}));
    }
    noteDrawn();
  }

  // ---- Input ------------------------------------------------------------------

  // A pointer event's place in the page, CSS px.
  function pagePoint(e) {
    const k = devicePixelRatio / fit / scale;
    return {x: (e.clientX - offsetX) * k, y: (e.clientY - offsetY) * k};
  }

  let pendingMove = null;
  function flushMove() {
    if (pendingMove) {
      send(pendingMove);
      pendingMove = null;
    }
  }

  // The modifier keys down during an event, as every Mac event says: the
  // page's follow them, so a ⌘ whose release never came here (⌘-Tab away)
  // doesn't stay down, and ⌘-click opens a new tab as in Chrome.
  function modifiers(e) {
    const down = [];
    if (e.shiftKey) down.push('Shift');
    if (e.ctrlKey) down.push('Control');
    if (e.altKey) down.push('Alt');
    if (e.metaKey) down.push('Meta');
    return down;
  }

  // Touches, when the page that hosts this one handles them (share.js).
  const hostTouches = (e) => e.pointerType === 'touch' && window.airsideTouch;

  skiaCanvas.addEventListener('pointermove', (e) => {
    if (hostTouches(e)) return;
    const p = pagePoint(e);
    pendingMove = {t: 'mouse', e: 'move', x: p.x, y: p.y, buttons: e.buttons,
                   modifiers: modifiers(e)};
  });
  skiaCanvas.addEventListener('pointerdown', (e) => {
    if (hostTouches(e)) return;
    if (e.button !== 0 && e.button !== 2) return;
    e.preventDefault();
    keys.style.left = `${e.clientX}px`;  // where the input method's window opens
    keys.style.top = `${e.clientY}px`;
    keys.focus({preventScroll: true});
    skiaCanvas.setPointerCapture(e.pointerId);
    flushMove();
    const p = pagePoint(e);
    send({t: 'mouse', e: 'down', x: p.x, y: p.y, b: e.button, n: Math.max(1, e.detail),
          modifiers: modifiers(e)});
  });
  skiaCanvas.addEventListener('pointerup', (e) => {
    if (hostTouches(e)) return;
    if (e.button !== 0 && e.button !== 2) return;
    flushMove();
    const p = pagePoint(e);
    send({t: 'mouse', e: 'up', x: p.x, y: p.y, b: e.button, n: Math.max(1, e.detail),
          modifiers: modifiers(e)});
  });
  skiaCanvas.addEventListener('contextmenu', (e) => e.preventDefault());

  skiaCanvas.addEventListener('wheel', (e) => {
    e.preventDefault();
    const unit = e.deltaMode === 1 ? 40 : e.deltaMode === 2 ? innerHeight : 1;
    wheelAt(e, e.deltaX * unit, e.deltaY * unit);
  }, {passive: false});

  // A scroll by dx, dy (this window's CSS px) at `e` (clientX, clientY).
  function wheelAt(e, deltaX, deltaY) {
    // The viewer's CSS px to the page's.
    const k = devicePixelRatio / fit / scale;
    const dx = deltaX * k, dy = deltaY * k;
    const p = pagePoint(e);
    flushMove();
    send({t: 'wheel', x: p.x, y: p.y, dx, dy, modifiers: modifiers(e)});
    // (One that scrolled nothing doesn't count.)
    if (!wheelSent || performance.now() - wheelSent > 1000) wheelSent = performance.now();
    if (!M || jpegMode) return;
    // Scroll here now; the server's offsets catch up (wasm/viewer.cc).
    const devX = p.x * scale, devY = p.y * scale;
    const target = M._tw_scroll_target(devX, devY, dx, dy);
    const unitScale = target ? M._tw_scroll_scale(target) : 0;
    if (unitScale > 0 && M._tw_scroll_by(target, dx * scale / unitScale, dy * scale / unitScale)) {
      dirty = true;
      sendRegions();
    }
    lastWheel = performance.now();
  }

  // Keys come to the hidden text field, so the input method works there.
  let composing = false;
  keys.addEventListener('keydown', (e) => {
    if (composing || e.isComposing || e.keyCode === 229) return;
    // ⌘V / Ctrl+V: the browser's paste event brings the text.
    if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'v') return;
    e.preventDefault();
    const text = e.key.length === 1 && !e.metaKey && !e.ctrlKey ? e.key : '';
    flushMove();
    send({t: 'key', e: 'down', key: e.key, text, modifiers: modifiers(e)});
    keySent = performance.now();
    keyArrived = 0;
  });
  keys.addEventListener('keyup', (e) => {
    if (composing || e.isComposing || e.keyCode === 229) return;
    if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'v') return;
    e.preventDefault();
    send({t: 'key', e: 'up', key: e.key, text: '', modifiers: modifiers(e)});
  });
  keys.addEventListener('compositionstart', () => composing = true);
  keys.addEventListener('compositionend', (e) => {
    composing = false;
    keys.value = '';
    if (e.data) {
      // What the input method made, as typed.
      send({t: 'key', e: 'down', text: e.data});
      send({t: 'key', e: 'up', text: e.data});
    }
  });
  keys.addEventListener('input', () => {
    if (!composing) keys.value = '';
  });
  keys.addEventListener('paste', (e) => {
    e.preventDefault();
    const text = e.clipboardData.getData('text/plain');
    if (text) send({t: 'paste', text});
  });

  // The pane: the page follows it while this viewer's client owns the tab.
  let sizeTimer = 0;
  function sendSize() {
    const box = stageBox();
    // A pane smaller than a window can be (a phone: share.js says how
    // small, airsideMinPane {w, h}) asks for the smallest window of its
    // shape, so the page still fills it, scaled down.
    const min = window.airsideMinPane;
    const k = min ? Math.max(1, min.w / box.width, min.h / box.height) : 1;
    send({t: 'size', w: Math.round(box.width * k), h: Math.round(box.height * k)});
  }
  document.addEventListener('visibilitychange', () => {
    if (!document.hidden && ws && ws.readyState === WebSocket.OPEN) {
      sendSize();
    }
  });
  addEventListener('resize', () => {
    layout();
    clearTimeout(sizeTimer);
    sizeTimer = setTimeout(sendSize, 150);
  });

  // For a page that hosts this one (share.js).
  window.airsideViewer = {
    send,
    flushMove,
    // CSS px in the page, from a point in this window.
    pagePoint,
    wheelAt,
    layout: () => { layout(); clearTimeout(sizeTimer); sizeTimer = setTimeout(sendSize, 150); },
    // Moves the page up (dy < 0) or back, on this screen only.
    setShift(dy) {
      if (dy === shiftY) return;
      shiftY = dy;
      layout();
    },
    // A rect in the page (CSS px) in this window, without the shift.
    pageRect(r) {
      const k = fit * scale / devicePixelRatio;
      const y = offsetY - shiftY;
      return {left: offsetX + r.x * k, top: y + r.y * k,
              right: offsetX + (r.x + r.width) * k, bottom: y + (r.y + r.height) * k};
    },
    keys,
  };

  // A ?defer page's tab (once): its stream starts now. False if it has one.
  window.airsideOpen = (id, who) => {
    if (ws || !deferred) return false;
    tab = id;
    if (who) client = who;
    connect();
    return true;
  };

  // ---- Start ------------------------------------------------------------------

  async function start() {
    if (jpegMode) {
      skiaCanvas.style.background = 'transparent';
      layout();
      if (!deferred) connect();
      return;
    }
    // The stream starts while Skia loads; its messages wait for it.
    if (!deferred) connect();
    const wasm = window.airsideWasmUrl;
    M = await AirsideViewer({
      locateFile: (file) => wasm && file.endsWith('.wasm') ? wasm : file,
    });
    const selector = new TextEncoder().encode('#skia\0');
    const at = M._malloc(selector.length);
    M.HEAPU8.set(selector, at);
    const ok = M._tw_init(at);
    M._free(at);
    if (!ok) {
      M = null;
      note.textContent = 'This browser has no WebGL 2.';
      note.style.display = 'block';
      if (ws) {
        ws.onclose = null;
        ws.close();
      }
      return;
    }
    layout();
    requestAnimationFrame(frame);
    pump();
  }

  start();
})();
