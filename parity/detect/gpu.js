(async () => {
  const a = await navigator.gpu.requestAdapter();
  const info = {}; for (const k in a.info) info[k] = a.info[k];
  const limits = {}; for (const k in a.limits) limits[k] = a.limits[k];
  window.__gpu = JSON.stringify({info, features: [...a.features].sort(), limits, fallback: a.isFallbackAdapter, wgsl: [...(navigator.gpu.wgslLanguageFeatures || [])].sort(), pref: navigator.gpu.getPreferredCanvasFormat()});
})();
