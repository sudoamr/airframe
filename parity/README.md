# parity: does our build look like Google Chrome?

`collect.html` records what a page can observe (navigator and client hints, `window.chrome`,
Google-service features, codecs and DRM, speech voices, permission defaults, WebGL/WebGPU,
geometry, request headers in arrival order). `run.py` opens it in a browser with a fresh
temporary profile, with no automation and no debugging port, and saves the result.
`diff.py` lists every difference.

```sh
python3 run.py chrome      ../../../.ref/"Google Chrome.app"    # reference
python3 run.py airside      ../../out/Release/Chromium.app
python3 diff.py results/chrome.json results/airside.json
```

Two runs of the same browser differ only in the Referer (the label), so every other
difference is real. Not covered yet: the TLS/HTTP2 fingerprint (needs a TLS server that
records the ClientHello), and input behaviour (that's `prototype/detect`).
