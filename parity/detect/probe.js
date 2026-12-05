(async () => {
  const perms = ["accelerometer","ambient-light-sensor","background-fetch","background-sync","bluetooth","camera","captured-surface-control","clipboard-read","clipboard-write","display-capture","fullscreen","geolocation","gyroscope","idle-detection","keyboard-lock","local-fonts","local-network-access","magnetometer","microphone","midi","nfc","notifications","payment-handler","periodic-background-sync","persistent-storage","pointer-lock","push","screen-wake-lock","speaker-selection","storage-access","system-wake-lock","top-level-storage-access","window-management","web-app-installation"];
  const p = {};
  for (const n of perms) {
    try { p[n] = (await navigator.permissions.query(n === "push" ? {name: n, userVisibleOnly: true} : {name: n})).state; }
    catch (e) { p[n] = "ERR " + e.name; }
  }
  const mq = {};
  const q = ["(prefers-color-scheme: dark)","(prefers-reduced-motion: reduce)","(prefers-contrast: more)","(prefers-contrast: less)","(prefers-contrast: custom)","(forced-colors: active)","(inverted-colors: inverted)","(prefers-reduced-transparency: reduce)","(prefers-reduced-data: reduce)","(dynamic-range: high)","(video-dynamic-range: high)","(color-gamut: srgb)","(color-gamut: p3)","(color-gamut: rec2020)","(hover: hover)","(any-hover: hover)","(pointer: fine)","(any-pointer: fine)","(pointer: coarse)","(display-mode: browser)","(display-mode: standalone)","(display-mode: fullscreen)","(display-mode: minimal-ui)","(display-mode: window-controls-overlay)","(display-mode: picture-in-picture)","(monochrome)","(scripting: enabled)","(update: fast)","(overflow-block: scroll)","(orientation: landscape)","(device-posture: continuous)","(navigation-controls: back-button)"];
  for (const s of q) mq[s] = matchMedia(s).matches;
  let bt = null; try { bt = navigator.bluetooth ? await navigator.bluetooth.getAvailability() : "none"; } catch (e) { bt = "ERR " + e.name; }
  let share = typeof navigator.canShare;
  let gpu = null; try { const a = await navigator.gpu?.requestAdapter(); gpu = a ? [a.info?.vendor, a.info?.architecture, [...a.features].length] : null; } catch (e) { gpu = "ERR"; }
  let devices = null; try { devices = (await navigator.mediaDevices.enumerateDevices()).map(d => d.kind); } catch (e) { devices = "ERR"; }
  let storage = null; try { const e = await navigator.storage.estimate(); storage = Math.round(e.quota / 1e9); } catch (e) {}
  let kb = null; try { kb = navigator.keyboard ? (await navigator.keyboard.getLayoutMap()).size : null; } catch (e) { kb = "ERR " + e.name; }
  let fonts = getComputedStyle(document.body).fontFamily;
  window.__probe = JSON.stringify({p, mq, bt, share, gpu, devices, storage, kb, fonts, dpr: devicePixelRatio, screen: [screen.width, screen.height, screen.availWidth, screen.availHeight, screen.colorDepth], ua: navigator.userAgent});
})();
