// Loaded before the preview and settings. Keep the original storage key for upgrades.
(() => {
  const storageKey = 'leonida.studio.v1';
  const version = 2;
  const defaults = Object.freeze({
    mode: 'a', reverse: false, language: 'both', sweep: true, originalOnly: false,
    color: 'auto', info: true, gap: -4, scale: .7, hud: true, mica: false,
    ped: 'head', radio: 'zh', police: 'zh', board: true
  });
  const ranges = Object.freeze({
    scale: Object.freeze({ min: .5, max: 1, step: .05, suffix: '×' }),
    gap: Object.freeze({ min: -6, max: 0, step: .25, suffix: ' px' })
  });
  const choices = {
    mode: ['a','b'], language: ['both','zh','en'], ped: ['head','bottom','off'],
    radio: ['zh','en','both','off'], police: ['zh','en','both','off']
  };
  const groups = {
    general: ['hud','scale'], lyrics: ['mode','reverse','language','sweep','originalOnly','color','info','gap'],
    radio: ['radio'], board: ['police','board','mica'], ped: ['ped'], font: ['gap','scale']
  };

  function normalize(input) {
    const result = { ...defaults };
    for (const key of Object.keys(defaults)) {
      const value = input?.[key];
      if (typeof value !== typeof defaults[key]) continue;
      if (choices[key] && !choices[key].includes(value)) continue;
      if (key === 'color' && value !== 'auto' && !/^#[0-9a-f]{6}$/i.test(value)) continue;
      const range = ranges[key];
      if (range) {
        if (!Number.isFinite(value)) continue;
        const bounded = Math.max(range.min, Math.min(range.max, value));
        result[key] = Math.round(bounded / range.step) * range.step;
        result[key] = Number(result[key].toFixed(2));
      } else result[key] = value;
    }
    return result;
  }
  function load() {
    let saved;
    try { saved = JSON.parse(localStorage.getItem(storageKey)); } catch { return { ...defaults }; }
    if (!saved || typeof saved !== 'object' || Array.isArray(saved)) return { ...defaults };
    // Pre-v2 used a different scale range. Keep all unrelated preferences.
    if ((saved.version ?? 1) < version) delete saved.scale;
    return normalize(saved);
  }
  function save(state) {
    try {
      localStorage.setItem(storageKey, JSON.stringify({ ...state, version }));
      return true;
    } catch { return false; }
  }
  function resetGroup(name) {
    return Object.fromEntries(groups[name].map(key => [key, defaults[key]]));
  }
  window.StudioConfig = Object.freeze({ ranges, load, save, normalize, resetGroup });
})();
