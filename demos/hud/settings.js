/* Offline settings for the shared HUD demo. Include after settings.css. */
(() => {
  'use strict';
  if (window.__leonidaSettingsLoaded) return;
  window.__leonidaSettingsLoaded = true;

  function browserLanguage() {
    const preferences = navigator.languages?.length ? navigator.languages : [navigator.language];
    for (const tag of preferences) {
      if (!tag) continue;
      let locale;
      try { locale = new Intl.Locale(tag); } catch { continue; }
      if (locale.language === 'en') return 'en';
      if (locale.language === 'zh') return locale.maximize().script === 'Hant' ? 'zh-TW' : 'zh-CN';
    }
    return 'en';
  }

  const defaultLyrics = lang => lang === 'en' ? 'original' : 'both';
  const defaults = Object.freeze({
    spacing: -40, res: 1920, mica: false,
    ped: 'auto', bottom: 'translation', order: 'translation',
    karaoke: true, theme: 'sunset', showProgress: false, progressWidth: 65, showTime: true,
    pedBackground: 'none', pedOpacity: 30,
  });
  const themes = { sunset: '#ffcc70', tide: '#65f6e0', neon: '#ff85cc', mono: '#ffffff' };
  const storageKey = 'leonida.hud-demo.settings.v1';
  const languages = {
    'zh-CN': {
      title: '叠加层设置', subtitle: 'LEONIDA RADIO · 离线演示', appearance: '外观与字体', captions: '字幕与行人', tactical: '战术板', resources: '资源管理', diagnostics: '运行诊断',
      appearanceDesc: '调整界面与文字，效果即时同步至画面。', captionsDesc: '分别设置歌词、底部字幕和行人对话的呈现方式。', tacticalDesc: '调整画面中的警频战术板与材质。', resourcesDesc: '本地模拟资源；操作仅影响演示状态。', diagnosticsDesc: '查看共用状态与离线模拟检查结果。',
      language: '界面语言', resolution: '目标分辨率', spacing: '中文字符间距', compact: '紧凑 −40%', standard: '标准 0%', live: '实时字体预览', sample: '海岸公路畅通，在旧餐馆旁会合。',
      mica: '云母材质', micaHint: '将材质偏好同步至 HUD', lyrics: '右侧歌词', bottom: '底部字幕', ped: '行人字幕位置', auto: '自动', head: '头顶', bottomPos: '底部', both: '双语', original: '原文', translation: '译文',
      order: '双语显示顺序', translationFirst: '译文在上', originalFirst: '原文在上',
      board: '显示战术板', boardHint: '显示画面左上方的警频战术板',
      lyricSettings: '歌词设置', lyricSettingsDesc: '调整右侧歌词高亮与进度显示，即时同步至画面。',
      theme: '高亮主题', sunset: '落日琥珀', tide: '海潮青', neon: '霓虹粉', mono: '月白',
      karaoke: '逐字扫词', karaokeHint: '当前歌词逐字点亮', showProgress: '显示进度条', showProgressHint: '显示歌词底部的播放进度',
      showTime: '显示时间数字', showTimeHint: '进度条开启时生效，可单独隐藏数字', progressWidth: '进度行宽度', progressWidthHint: '占整行宽度的百分比，固定右对齐', progressPreview: '进度预览',
      pedBackground: '头顶字幕背景', none: '无背景', soft: '柔和渐变', pedOpacity: '背景强度',
      radio: '电台与播客', music: '音乐字幕', npc: '行人对话', police: '警用无线电', ready: '已就绪', disabled: '已停用', enable: '启用', disable: '停用', check: '校验资源', checked: '模拟校验通过', resourceNote: '内置原创占位内容，无需下载。启停操作控制本页模拟资源状态。',
      runtime: '运行状态', offline: '离线就绪', eventCount: '状态同步次数', activeResources: '启用资源', target: '目标画布', runCheck: '运行检查', clearLog: '清空记录', initialLog: '设置面板已就绪，等待状态变更。', passed: '共享接口字段有效；事件同步就绪；模拟资源检查通过。', cleared: '记录已清空。',
      save: '保存到本地', reset: '恢复默认', saved: '已保存到本地', restored: '已恢复默认，实时生效', changed: '更改已实时生效', loaded: '已载入本地设置', storageError: '浏览器限制本地保存，实时设置仍可使用', close: '关闭设置', shortcut: 'Ctrl + Alt + 0 开关 · Esc 关闭', simulated: '模拟态势',
    },
    'zh-TW': {
      title: '疊加層設定', subtitle: 'LEONIDA RADIO · 離線展示', appearance: '外觀與字體', captions: '字幕與行人', tactical: '戰術板', resources: '資源管理', diagnostics: '執行診斷',
      appearanceDesc: '調整介面與文字，效果即時同步至畫面。', captionsDesc: '分別設定歌詞、底部字幕和行人對話的顯示方式。', tacticalDesc: '調整畫面中的警頻戰術板與材質。', resourcesDesc: '本機模擬資源；操作僅影響展示狀態。', diagnosticsDesc: '查看共用狀態與離線模擬檢查結果。',
      language: '介面語言', resolution: '目標解析度', spacing: '中文字元間距', compact: '緊湊 −40%', standard: '標準 0%', live: '即時字體預覽', sample: '海岸公路暢通，在舊餐館旁會合。',
      mica: '雲母材質', micaHint: '將材質偏好同步至 HUD', lyrics: '右側歌詞', bottom: '底部字幕', ped: '行人字幕位置', auto: '自動', head: '頭頂', bottomPos: '底部', both: '雙語', original: '原文', translation: '譯文',
      order: '雙語顯示順序', translationFirst: '譯文在上', originalFirst: '原文在上',
      board: '顯示戰術板', boardHint: '顯示畫面左上方的警頻戰術板',
      lyricSettings: '歌詞設定', lyricSettingsDesc: '調整右側歌詞高亮與進度顯示，即時同步至畫面。',
      theme: '高亮主題', sunset: '落日琥珀', tide: '海潮青', neon: '霓虹粉', mono: '月白',
      karaoke: '逐字掃詞', karaokeHint: '目前歌詞逐字點亮', showProgress: '顯示進度條', showProgressHint: '顯示歌詞底部的播放進度',
      showTime: '顯示時間數字', showTimeHint: '進度條開啟時生效，可單獨隱藏數字', progressWidth: '進度列寬度', progressWidthHint: '佔整列寬度的百分比，固定靠右對齊', progressPreview: '進度預覽',
      pedBackground: '頭頂字幕背景', none: '無背景', soft: '柔和漸層', pedOpacity: '背景強度',
      radio: '電台與播客', music: '音樂字幕', npc: '行人對話', police: '警用無線電', ready: '已就緒', disabled: '已停用', enable: '啟用', disable: '停用', check: '校驗資源', checked: '模擬校驗通過', resourceNote: '內建原創佔位內容，無需下載。啟停操作控制本頁模擬資源狀態。',
      runtime: '執行狀態', offline: '離線就緒', eventCount: '狀態同步次數', activeResources: '啟用資源', target: '目標畫布', runCheck: '執行檢查', clearLog: '清空記錄', initialLog: '設定面板已就緒，等待狀態變更。', passed: '共用介面欄位有效；事件同步就緒；模擬資源檢查通過。', cleared: '記錄已清空。',
      save: '儲存至本機', reset: '恢復預設', saved: '已儲存至本機', restored: '已恢復預設，即時生效', changed: '變更已即時生效', loaded: '已載入本機設定', storageError: '瀏覽器限制本機儲存，即時設定仍可使用', close: '關閉設定', shortcut: 'Ctrl + Alt + 0 開關 · Esc 關閉', simulated: '模擬態勢',
    },
    en: {
      title: 'Overlay settings', subtitle: 'LEONIDA RADIO · OFFLINE DEMO', appearance: 'Appearance', captions: 'Captions & NPCs', tactical: 'Tactical board', resources: 'Resources', diagnostics: 'Diagnostics',
      appearanceDesc: 'Tune the interface and typography. Changes appear live.', captionsDesc: 'Choose how lyrics, bottom captions and NPC dialogue appear.', tacticalDesc: 'Adjust the police dispatch board and its material.', resourcesDesc: 'Local simulated resources. Controls affect demo state.', diagnosticsDesc: 'Inspect shared state and offline simulation checks.',
      language: 'Interface language', resolution: 'Target resolution', spacing: 'Chinese character spacing', compact: 'Compact −40%', standard: 'Standard 0%', live: 'LIVE FONT PREVIEW', sample: '海岸公路畅通，在旧餐馆旁会合。',
      mica: 'Mica material', micaHint: 'Sync the material preference to the HUD', lyrics: 'Right-side lyrics', bottom: 'Bottom captions', ped: 'NPC caption position', auto: 'Auto', head: 'Overhead', bottomPos: 'Bottom', both: 'Bilingual', original: 'Original', translation: 'Translation',
      order: 'Bilingual order', translationFirst: 'Translation on top', originalFirst: 'Original on top',
      board: 'Show tactical board', boardHint: 'Show police dispatch in the upper-left corner',
      lyricSettings: 'Lyrics', lyricSettingsDesc: 'Adjust lyric highlights and progress display live.',
      theme: 'Highlight theme', sunset: 'Sunset amber', tide: 'Tide teal', neon: 'Neon pink', mono: 'Moon white',
      karaoke: 'Word highlighting', karaokeHint: 'Illuminate the current lyric word by word', showProgress: 'Show progress bar', showProgressHint: 'Show playback progress below the lyrics',
      showTime: 'Show time numbers', showTimeHint: 'Applies when progress is on. Numbers can be hidden separately.', progressWidth: 'Progress row width', progressWidthHint: 'Percentage of the full row, aligned to the right', progressPreview: 'Progress preview',
      pedBackground: 'Overhead caption background', none: 'None', soft: 'Soft gradient', pedOpacity: 'Background strength',
      radio: 'Radio & podcasts', music: 'Music captions', npc: 'NPC dialogue', police: 'Police radio', ready: 'Ready', disabled: 'Disabled', enable: 'Enable', disable: 'Disable', check: 'Verify resources', checked: 'Simulated check passed', resourceNote: 'Original placeholder content is built in. Resource switches control this page’s simulated state.',
      runtime: 'Runtime', offline: 'Offline ready', eventCount: 'State sync events', activeResources: 'Active resources', target: 'Target canvas', runCheck: 'Run checks', clearLog: 'Clear log', initialLog: 'Settings ready. Waiting for state changes.', passed: 'Shared state valid. Event sync ready. Simulated resource check passed.', cleared: 'Log cleared.',
      save: 'Save locally', reset: 'Reset defaults', saved: 'Saved locally', restored: 'Defaults restored and applied', changed: 'Changes applied live', loaded: 'Local settings loaded', storageError: 'Local storage unavailable. Live settings remain available.', close: 'Close settings', shortcut: 'Ctrl + Alt + 0 to toggle · Esc to close', simulated: 'SIMULATED STATUS',
    },
  };
  const iconPaths = {
    appearance: '<path d="m4 17 6-14h2l6 14M6 12h10M3 20h18"/>',
    captions: '<rect x="3" y="4" width="18" height="14" rx="3"/><path d="m7 18-2 3M7 9h10M7 13h6"/>',
    lyricSettings: '<path d="M5 6h14M5 12h9M5 18h6M18 12v8m-3-3 3 3 3-3"/>',
    tactical: '<path d="m12 3 8 5v8l-8 5-8-5V8zM12 3v18M4 8l8 5 8-5"/>',
    resources: '<path d="m3 7 9-4 9 4-9 4zM3 7v10l9 4 9-4V7M12 11v10"/>',
    diagnostics: '<path d="M3 12h4l3-8 4 16 3-8h4"/>',
    close: '<path d="m6 6 12 12M18 6 6 18"/>',
  };
  const pages = ['appearance', 'captions', 'lyricSettings', 'tactical', 'resources', 'diagnostics'];
  const resourceNames = ['radio', 'music', 'npc', 'police'];
  let page = 'appearance';
  const defaultLocal = () => ({ tactical: true, resources: { radio: true, music: true, npc: true, police: true } });
  let local = defaultLocal();
  let syncCount = 0;
  let statusKey = 'changed';
  let logKey = 'initialLog';
  let logTime = '';
  let panel;
  let returnFocus;
  let renderedLanguage;
  let previewChannel = 'lyrics';

  const captionModes = ['both', 'original', 'translation'];
  function validState(value) {
    const lang = Object.hasOwn(languages, value?.lang) ? value.lang : browserLanguage();
    const state = { ...defaults, lang, lyrics: defaultLyrics(lang) };
    if (!value || typeof value !== 'object') return state;
    if (typeof value.spacing === 'number' && Number.isFinite(value.spacing)) state.spacing = Math.max(-50, Math.min(0, Math.round(value.spacing)));
    if ([1920, 2560, 3840].includes(value.res)) state.res = value.res;
    for (const key of ['mica', 'karaoke', 'showProgress', 'showTime']) {
      if (typeof value[key] === 'boolean') state[key] = value[key];
    }
    if (Object.hasOwn(themes, value.theme)) state.theme = value.theme;
    if (typeof value.progressWidth === 'number' && Number.isFinite(value.progressWidth)) state.progressWidth = Math.max(45, Math.min(100, Math.round(value.progressWidth)));
    if (['none', 'soft'].includes(value.pedBackground)) state.pedBackground = value.pedBackground;
    if (typeof value.pedOpacity === 'number' && Number.isFinite(value.pedOpacity)) state.pedOpacity = Math.max(10, Math.min(60, Math.round(value.pedOpacity)));
    if (['auto', 'head', 'bottom'].includes(value.ped)) state.ped = value.ped;
    if (['translation', 'original'].includes(value.order)) state.order = value.order;
    for (const key of ['lyrics', 'bottom']) if (captionModes.includes(value[key])) state[key] = value[key];
    return state;
  }

  let lyricsManual = captionModes.includes(window.demo?.lyrics);
  window.demo = validState(window.demo);
  try {
    const saved = JSON.parse(localStorage.getItem(storageKey) || 'null');
    if (saved && [1, 2].includes(saved.version) && saved.demo && typeof saved.demo === 'object') {
      Object.assign(window.demo, validState(saved.demo));
      // Older snapshots stored the mode without recording whether it was chosen manually.
      lyricsManual = saved.lyricsManual !== false && captionModes.includes(saved.demo.lyrics);
      // Version 1 controlled a separate simulated overlay, so start dispatch enabled.
      local.tactical = saved.version === 2 ? saved.tactical !== false : true;
      for (const name of resourceNames) if (typeof saved.resources?.[name] === 'boolean') local.resources[name] = saved.resources[name];
      statusKey = 'loaded';
    }
  } catch { statusKey = 'storageError'; }

  const text = (key) => languages[window.demo.lang][key];
  const icon = (name) => `<svg viewBox="0 0 24 24" aria-hidden="true">${iconPaths[name] || iconPaths.resources}</svg>`;
  const select = (key, values) => `<select data-state="${key}" id="lr-${key}">${values.map(([value, label]) => `<option value="${value}">${label}</option>`).join('')}</select>`;
  const row = (key, control, hint = '') => {
    const controlId = { language: 'lang', resolution: 'res', board: 'tactical' }[key] || key;
    const label = `<label class="lr-row-label" for="lr-${controlId}">${text(key)}</label>`;
    return `<div class="lr-row"><div>${label}${hint ? `<div class="lr-hint">${hint}</div>` : ''}</div>${control}</div>`;
  };
  const toggle = (key, checked, label) => `<button type="button" class="lr-switch" id="lr-${key}" role="switch" aria-label="${label}" aria-checked="${checked}" data-toggle="${key}"></button>`;

  function preview() {
    return `<div class="lr-preview">
      <div class="lr-preview-meta"><span class="lr-dot"></span>${text('live')}</div>
      <div class="lr-preview-lines">
        <div class="lr-preview-zh" lang="${window.demo.lang === 'zh-TW' ? 'zh-TW' : 'zh-CN'}"></div>
        <div class="lr-preview-en" lang="en">The coast road is clear. Meet me by the old diner.</div>
      </div>
    </div>`;
  }

  function updatePreview() {
    const lines = panel.querySelector('.lr-preview-lines');
    if (!lines || panel.hidden) return;
    const translation = lines.querySelector('.lr-preview-zh');
    const original = lines.querySelector('.lr-preview-en');
    const mode = page === 'appearance' ? 'both' : window.demo[previewChannel];
    translation.hidden = mode === 'original';
    original.hidden = mode === 'translation';
    if (window.demo.order === 'original') lines.append(original, translation);
    else lines.append(translation, original);
    window.setMapleText(translation, text('sample'));
  }

  function appearance() {
    return `<div class="lr-card lr-slider-card"><div class="lr-slider-top"><label for="lr-spacing">${text('spacing')}</label><output class="lr-spacing-value" id="lr-spacing-value" for="lr-spacing"></output></div>
      <input type="range" id="lr-spacing" data-state="spacing" min="-50" max="0" step="1"><div class="lr-scale"><span>−50%</span><span>0%</span></div>
      <div class="lr-shortcuts"><button type="button" class="lr-small-button" data-spacing="-40">${text('compact')}</button><button type="button" class="lr-small-button" data-spacing="0">${text('standard')}</button></div></div>
      ${preview()}<div class="lr-card">${row('language', select('lang', [['zh-CN', '简体中文'], ['zh-TW', '繁體中文'], ['en', 'English']]))}${row('resolution', select('res', [[1920, '1920 × 1080'], [2560, '2560 × 1440'], [3840, '3840 × 2160']]))}</div>`;
  }

  function captions() {
    const modes = captionModes.map(value => [value, text(value)]);
    return `<div class="lr-card">${row('lyrics', select('lyrics', modes))}${row('bottom', select('bottom', modes))}${row('order', select('order', [['translation', text('translationFirst')], ['original', text('originalFirst')]]))}${row('ped', select('ped', [['auto', text('auto')], ['head', text('head')], ['bottom', text('bottomPos')]]))}${row('pedBackground', select('pedBackground', [['none', text('none')], ['soft', text('soft')]]))}</div>
      <div class="lr-card lr-slider-card lr-ped-opacity" hidden><div class="lr-slider-top"><label for="lr-pedOpacity">${text('pedOpacity')}</label><output class="lr-spacing-value" id="lr-pedOpacity-value" for="lr-pedOpacity"></output></div><input type="range" id="lr-pedOpacity" data-state="pedOpacity" min="10" max="60" step="1"><div class="lr-scale"><span>10%</span><span>60%</span></div></div>${preview()}`;
  }

  function lyricSettings() {
    return `<div class="lr-section-title lr-theme-title" id="lr-theme-label">${text('theme')}</div>
      <div class="lr-themes" role="group" aria-labelledby="lr-theme-label">${Object.entries(themes).map(([name, color]) => `<button type="button" class="lr-theme" data-theme="${name}" style="--lr-theme-color:${color}" aria-pressed="false"><span class="lr-theme-swatch" aria-hidden="true"></span><span>${text(name)}</span><span class="lr-theme-check" aria-hidden="true">✓</span></button>`).join('')}</div>
      <div class="lr-card lr-lyrics-options">${row('karaoke', toggle('karaoke', window.demo.karaoke, text('karaoke')), text('karaokeHint'))}${row('showProgress', toggle('showProgress', window.demo.showProgress, text('showProgress')), text('showProgressHint'))}${row('showTime', toggle('showTime', window.demo.showTime, text('showTime')), text('showTimeHint'))}</div>
      <div class="lr-card lr-slider-card lr-width-card"><div class="lr-slider-top"><label for="lr-progressWidth">${text('progressWidth')}</label><output class="lr-spacing-value" id="lr-progressWidth-value" for="lr-progressWidth"></output></div><input type="range" id="lr-progressWidth" data-state="progressWidth" min="45" max="100" step="1" aria-describedby="lr-progressWidth-hint"><div class="lr-scale"><span>45%</span><span>100%</span></div><div class="lr-hint" id="lr-progressWidth-hint">${text('progressWidthHint')}</div>
      <div class="lr-progress-preview" role="img" aria-label="${text('progressPreview')}"><div class="lr-progress-row"><span class="lr-progress-time">01:42</span><span class="lr-progress-track"><span></span></span><span class="lr-progress-time">03:28</span></div></div></div>`;
  }

  function tactical() {
    return `<div class="lr-card">${row('board', toggle('tactical', local.tactical, text('board')), text('boardHint'))}${row('mica', toggle('mica', window.demo.mica, text('mica')), text('micaHint'))}</div>`;
  }

  function resources() {
    return `<div class="lr-card">${resourceNames.map(name => `<div class="lr-resource" data-resource-row="${name}"><div class="lr-resource-icon">${icon(name === 'npc' ? 'captions' : 'resources')}</div><div><div class="lr-row-label">${text(name)}</div><div class="lr-hint" data-resource-status="${name}"></div></div><button type="button" class="lr-small-button" data-resource="${name}"></button></div>`).join('')}</div><p class="lr-note">${text('resourceNote')}</p><button type="button" class="lr-button" data-action="verify" style="margin-top:13px">${text('check')}</button>`;
  }

  function diagnostics() {
    return `<div class="lr-diagnostic"><div class="lr-metric"><div class="lr-hint">${text('runtime')}</div><div class="lr-metric-value" style="font-size:15px">${text('offline')}</div></div><div class="lr-metric"><div class="lr-hint">${text('eventCount')}</div><div class="lr-metric-value" data-metric="events"></div></div><div class="lr-metric"><div class="lr-hint">${text('activeResources')}</div><div class="lr-metric-value" data-metric="resources"></div></div><div class="lr-metric"><div class="lr-hint">${text('target')}</div><div class="lr-metric-value" style="font-size:14px" data-metric="resolution"></div></div></div><div style="display:flex;gap:8px;flex-wrap:wrap"><button type="button" class="lr-button" data-action="diagnose">${text('runCheck')}</button><button type="button" class="lr-button" data-action="clear">${text('clearLog')}</button></div><div class="lr-log" role="log" aria-live="polite"></div>`;
  }

  function render() {
    renderedLanguage = window.demo.lang;
    panel.lang = window.demo.lang;
    panel.dataset.page = page;
    panel.setAttribute('aria-label', text('title'));
    panel.innerHTML = `<header class="lr-header"><div class="lr-logo">${icon('diagnostics')}</div><div><div class="lr-title">${text('title')}</div><div class="lr-subtitle">${text('subtitle')}</div></div><button type="button" class="lr-close" data-action="close" aria-label="${text('close')}" title="${text('shortcut')}">${icon('close')}</button></header><div class="lr-main"><nav class="lr-nav" aria-label="${text('title')}">${pages.map(name => `<button type="button" data-page="${name}" title="${text(name)}" ${page === name ? 'aria-current="page"' : ''}>${icon(name)}<span>${text(name)}</span></button>`).join('')}</nav><section class="lr-content" id="lr-page-content" aria-labelledby="lr-page-title"><h2 id="lr-page-title">${text(page)}</h2><p class="lr-description">${text(page + 'Desc')}</p>${({ appearance, captions, lyricSettings, tactical, resources, diagnostics })[page]()}</section></div><footer class="lr-footer"><span class="lr-status" role="status" aria-live="polite"></span><button type="button" class="lr-button" data-action="reset">${text('reset')}</button><button type="button" class="lr-button lr-primary" data-action="save">${text('save')}</button></footer>`;
    sync();
  }

  function sync() {
    for (const control of panel.querySelectorAll('[data-state]')) control.value = String(window.demo[control.dataset.state]);
    for (const key of ['spacing', 'progressWidth', 'pedOpacity']) {
      const output = panel.querySelector(`#lr-${key}-value`);
      if (output) output.textContent = `${window.demo[key]}%`;
      const slider = panel.querySelector(`#lr-${key}`);
      if (slider) slider.setAttribute('aria-valuetext', `${window.demo[key]}%`);
    }
    for (const button of panel.querySelectorAll('[data-spacing]')) button.setAttribute('aria-pressed', String(Number(button.dataset.spacing) === window.demo.spacing));
    for (const button of panel.querySelectorAll('[data-toggle]')) button.setAttribute('aria-checked', String(button.dataset.toggle === 'tactical' ? local.tactical : window.demo[button.dataset.toggle]));
    for (const button of panel.querySelectorAll('button[data-theme]')) button.setAttribute('aria-pressed', String(button.dataset.theme === window.demo.theme));
    const pedOpacityCard = panel.querySelector('.lr-ped-opacity');
    if (pedOpacityCard) pedOpacityCard.hidden = window.demo.pedBackground !== 'soft';
    const timeToggle = panel.querySelector('#lr-showTime');
    if (timeToggle) {
      timeToggle.disabled = !window.demo.showProgress;
      timeToggle.closest('.lr-row').classList.toggle('lr-inactive', !window.demo.showProgress);
    }
    const progressPreview = panel.querySelector('.lr-progress-preview');
    if (progressPreview) {
      progressPreview.hidden = !window.demo.showProgress;
      progressPreview.style.setProperty('--lr-progress-color', themes[window.demo.theme]);
      progressPreview.querySelector('.lr-progress-row').style.width = `${window.demo.progressWidth}%`;
      for (const time of progressPreview.querySelectorAll('.lr-progress-time')) time.hidden = !window.demo.showTime;
    }
    for (const name of resourceNames) {
      const button = panel.querySelector(`[data-resource="${name}"]`);
      if (!button) continue;
      button.textContent = text(local.resources[name] ? 'disable' : 'enable');
      button.setAttribute('aria-label', `${button.textContent} · ${text(name)}`);
      button.setAttribute('aria-pressed', String(local.resources[name]));
      panel.querySelector(`[data-resource-row="${name}"]`).dataset.enabled = String(local.resources[name]);
      panel.querySelector(`[data-resource-status="${name}"]`).textContent = text(local.resources[name] ? 'ready' : 'disabled');
    }
    const metrics = { events: syncCount, resources: `${Object.values(local.resources).filter(Boolean).length} / 4`, resolution: `${window.demo.res} × ${window.demo.res * 9 / 16}` };
    for (const metric of panel.querySelectorAll('[data-metric]')) metric.textContent = metrics[metric.dataset.metric];
    const log = panel.querySelector('.lr-log');
    if (log) log.textContent = `${logTime ? '[' + logTime + '] ' : ''}${text(logKey)}\n\n${JSON.stringify(validState(window.demo), null, 2)}`;
    panel.querySelector('.lr-status').textContent = text(statusKey);
    const dispatch = document.getElementById('dispatch');
    if (dispatch) dispatch.hidden = !local.tactical;
    updatePreview();
  }

  function broadcast() {
    statusKey = 'changed';
    window.dispatchEvent(new Event('demochange'));
  }

  function setOpen(open) {
    if (panel.hidden === !open) return;
    if (open) {
      returnFocus = document.activeElement;
      panel.hidden = false;
      panel.querySelector('[aria-current="page"]').focus({ preventScroll: true });
      updatePreview();
    } else {
      panel.hidden = true;
      if (returnFocus?.isConnected) returnFocus.focus({ preventScroll: true });
    }
    const opener = document.getElementById('openSettings');
    if (opener) opener.setAttribute('aria-expanded', String(open));
  }

  function mount() {
    panel = document.createElement('section');
    panel.id = 'lr-settings';
    panel.className = 'lr-settings';
    panel.hidden = location.hash !== '#settings';
    panel.setAttribute('role', 'dialog');
    panel.setAttribute('aria-modal', 'false');
    document.body.append(panel);
    render();

    panel.addEventListener('input', (event) => {
      const key = event.target.dataset.state;
      if (!['spacing', 'progressWidth', 'pedOpacity'].includes(key)) return;
      window.demo[key] = Number(event.target.value);
      broadcast();
    });
    panel.addEventListener('change', (event) => {
      const key = event.target.dataset.state;
      if (!key || ['spacing', 'progressWidth', 'pedOpacity'].includes(key)) return;
      if (key === 'lyrics' || key === 'bottom') previewChannel = key;
      if (key === 'lyrics') lyricsManual = true;
      if (key === 'lang' && !lyricsManual) window.demo.lyrics = defaultLyrics(event.target.value);
      window.demo[key] = key === 'res' ? Number(event.target.value) : event.target.value;
      broadcast();
      if (key === 'lang') panel.querySelector('[data-state="lang"]').focus({ preventScroll: true });
    });
    panel.addEventListener('click', (event) => {
      const button = event.target.closest('button');
      if (!button || !panel.contains(button)) return;
      if (button.dataset.page) {
        page = button.dataset.page;
        render();
        panel.querySelector('[aria-current="page"]').focus({ preventScroll: true });
        return;
      }
      if (button.hasAttribute('data-spacing')) {
        window.demo.spacing = Number(button.dataset.spacing);
        broadcast();
        return;
      }
      if (button.dataset.theme) {
        window.demo.theme = button.dataset.theme;
        broadcast();
        return;
      }
      if (button.dataset.toggle) {
        const key = button.dataset.toggle;
        if (key === 'tactical') local.tactical = !local.tactical;
        else window.demo[key] = !window.demo[key];
        broadcast();
        return;
      }
      if (button.dataset.resource) {
        const name = button.dataset.resource;
        local.resources[name] = !local.resources[name];
        broadcast();
        return;
      }
      switch (button.dataset.action) {
        case 'close': setOpen(false); break;
        case 'reset':
          previewChannel = 'lyrics';
          lyricsManual = false;
          Object.assign(window.demo, validState());
          local = defaultLocal();
          logKey = 'initialLog';
          logTime = '';
          broadcast();
          statusKey = 'restored';
          try { localStorage.removeItem(storageKey); } catch { statusKey = 'storageError'; }
          sync();
          break;
        case 'save':
          try {
            localStorage.setItem(storageKey, JSON.stringify({ version: 2, demo: validState(window.demo), lyricsManual, ...local }));
            statusKey = 'saved';
          } catch { statusKey = 'storageError'; }
          sync();
          break;
        case 'verify':
        case 'diagnose':
          logKey = 'passed';
          logTime = new Date().toLocaleTimeString(window.demo.lang, { hour12: false });
          statusKey = 'checked';
          sync();
          break;
        case 'clear':
          logKey = 'cleared';
          logTime = '';
          sync();
          break;
      }
    });
    window.addEventListener('demochange', () => {
      Object.assign(window.demo, validState(window.demo));
      syncCount += 1;
      if (renderedLanguage !== window.demo.lang) render();
      else sync();
    });
    window.addEventListener('resize', updatePreview);
    document.addEventListener('click', (event) => {
      const target = event.target.closest?.('#openSettings');
      if (!target) return;
      event.preventDefault();
      setOpen(panel.hidden);
      if (!panel.hidden) returnFocus = target;
    });
    document.addEventListener('keydown', (event) => {
      if (event.ctrlKey && event.altKey && (event.code === 'Digit0' || event.code === 'Numpad0' || event.key === '0')) {
        if (event.repeat) return;
        event.preventDefault();
        setOpen(panel.hidden);
      } else if (event.key === 'Escape' && !panel.hidden) {
        event.preventDefault();
        event.stopPropagation();
        setOpen(false);
      }
    });
    const opener = document.getElementById('openSettings');
    if (opener) {
      opener.setAttribute('aria-controls', panel.id);
      opener.setAttribute('aria-expanded', String(!panel.hidden));
    }
    document.fonts?.ready.then(() => sync());
    document.fonts?.addEventListener('loadingdone', updatePreview);
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', mount, { once: true });
  else mount();
})();
