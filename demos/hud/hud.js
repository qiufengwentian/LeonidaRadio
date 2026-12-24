(() => {
  'use strict';

  const copy = {
    'zh-CN': {
      dispatchTitle: '警频战术板', dispatchConfirmed: '确认目击', dispatchSightingAge: '2 秒前',
      dispatchLocation: '海滨区 · 海风大道 · 向东步行', dispatchArmed: '持械',
      dispatchSuspect: '1 名嫌疑人 · 女性 · 中等身材', dispatchTop: '浅色外套', dispatchTrousers: '深色长裤',
      dispatchPatrol: '巡逻车 · 正在接近 · 南侧', dispatchPatrolAge: '5 秒前',
      dispatchBackup: '请求增援', dispatchBackupLocation: '海风大道东段',
      pedSpeaker: '路人', pedLine: '走吧，还来得及看最后一点晚霞。',
      radioSpeaker: 'SUNSET FM · 主持人', onAir: '直播', settings: '显示设置',
      radioTranslation: '把车窗摇下来吧，让海风陪你走完这一段。',
      lyricsTitle: '音乐歌词', playbackProgress: '模拟播放进度'
    },
    'zh-TW': {
      dispatchTitle: '警頻戰術板', dispatchConfirmed: '確認目擊', dispatchSightingAge: '2 秒前',
      dispatchLocation: '海濱區 · 海風大道 · 向東步行', dispatchArmed: '持械',
      dispatchSuspect: '1 名嫌疑人 · 女性 · 中等身材', dispatchTop: '淺色外套', dispatchTrousers: '深色長褲',
      dispatchPatrol: '巡邏車 · 正在接近 · 南側', dispatchPatrolAge: '5 秒前',
      dispatchBackup: '請求增援', dispatchBackupLocation: '海風大道東段',
      pedSpeaker: '路人', pedLine: '走吧，還來得及看最後一點晚霞。',
      radioSpeaker: 'SUNSET FM · 主持人', onAir: '直播', settings: '顯示設定',
      radioTranslation: '把車窗搖下來吧，讓海風陪你走完這一段。',
      lyricsTitle: '音樂歌詞', playbackProgress: '模擬播放進度'
    },
    en: {
      dispatchTitle: 'POLICE DISPATCH', dispatchConfirmed: 'Confirmed sighting', dispatchSightingAge: '2 s ago',
      dispatchLocation: 'Seafront · Seabreeze Ave · Walking east', dispatchArmed: 'Armed',
      dispatchSuspect: '1 suspect · Female · Medium build', dispatchTop: 'Light jacket', dispatchTrousers: 'Dark trousers',
      dispatchPatrol: 'Patrol car · Approaching · South', dispatchPatrolAge: '5 s ago',
      dispatchBackup: 'Backup requested', dispatchBackupLocation: 'Seabreeze Ave E',
      pedSpeaker: 'PASSERBY', pedLine: 'Come on. We can still catch the sunset.',
      radioSpeaker: 'SUNSET FM · HOST', onAir: 'ON AIR', settings: 'Display settings',
      radioTranslation: 'Roll your window down. Let the sea breeze take you home.',
      lyricsTitle: 'Music lyrics', playbackProgress: 'Simulated playback progress'
    }
  };

  // Original fictional lyrics. The demo has no audio.
  const lyrics = [
    ['The city wears a coat of gold', '这座城披上了金色外衣', '這座城披上了金色外衣'],
    ['We leave the crowded streets behind', '把拥挤街道留在身后', '把擁擠街道留在身後'],
    ['Your shadow dances next to mine', '你的影子与我并肩起舞', '你的影子與我並肩起舞'],
    ['Let the last light lead us home', '让最后一束光带我们回家', '讓最後一束光帶我們回家'],
    ['Where the ocean meets the road', '在海洋与公路相遇的地方', '在海洋與公路相遇的地方'],
    ['We have nowhere else to go', '此刻我们无须再去别处', '此刻我們無須再去別處'],
    ['Keep a little summer in your hands', '把一点夏天留在掌心', '把一點夏天留在掌心'],
    ['Leave our names upon the sand', '把我们的名字写在沙滩', '把我們的名字寫在沙灘'],
    ['If the evening takes its time', '如果黄昏愿意慢些离开', '如果黃昏願意慢些離開'],
    ['I will walk the shoreline by your side', '我会陪你沿着海岸走下去', '我會陪你沿著海岸走下去']
  ];
  const originalRadio = 'Roll your window down. Let the sea breeze take you home.';
  const stage = document.getElementById('stage');
  const hud = document.getElementById('hud');
  const track = document.getElementById('lyricTrack');
  const lyricsPanel = document.getElementById('lyrics');
  const progressRow = document.getElementById('songProgressRow');
  const progressRail = document.getElementById('songProgressRail');
  const progressFill = document.getElementById('songProgress');
  const songTime = document.getElementById('songTime');
  const pedCaption = document.getElementById('pedCaption');
  const pedFallback = document.getElementById('pedFallback');
  const canvas = document.createElement('canvas');
  const context = canvas.getContext('2d');
  const glyphMetrics = new Map();
  const started = performance.now();
  let activeLine = 3;
  let lyricRows = [];
  let displayedSecond = -1;
  const defaultAnchor = { x: .43, y: .57 };
  let pedOverride = null;
  let pedVisible = null;
  let pedX;
  let pedY;
  function localCopy() {
    return copy[window.demo.lang] || copy.en;
  }

  function setText(element, value) {
    element.textContent = value;
    if (!context || !/[\p{Script=Han}]/u.test(value)) return;
    const style = getComputedStyle(element);
    context.font = `${style.fontStyle} ${style.fontWeight} ${style.fontSize} ${style.fontFamily}`;
    const font = context.font;
    const compression = Math.min(50, Math.max(0, -Number(window.demo.spacing) || 0)) / 100;
    const fragment = document.createDocumentFragment();
    for (const character of value) {
      if (!/\p{Script=Han}/u.test(character)) {
        fragment.append(document.createTextNode(character));
        continue;
      }
      const key = `${font}|${character}`;
      let metrics = glyphMetrics.get(key);
      if (!metrics) {
        metrics = context.measureText(character);
        glyphMetrics.set(key, metrics);
      }
      const inkWidth = Math.max(0, metrics.actualBoundingBoxLeft + metrics.actualBoundingBoxRight);
      const sideBearing = Math.max(0, metrics.width - inkWidth);
      // Compress only measured side bearings. Visible ink always retains a gap.
      const advance = Math.max(inkWidth + .5, metrics.width - sideBearing * compression);
      const glyph = document.createElement('span');
      glyph.className = 'han';
      glyph.style.width = `${advance}px`;
      const ink = document.createElement('span');
      ink.textContent = character;
      ink.style.transform = `translateX(${(advance - inkWidth) / 2 + metrics.actualBoundingBoxLeft}px)`;
      glyph.append(ink);
      fragment.append(glyph);
    }
    element.replaceChildren(fragment);
  }

  window.setMapleText = setText;

  function fitStage() {
    const resolution = [1920, 2560, 3840].includes(Number(window.demo.res)) ? Number(window.demo.res) : 1920;
    const height = resolution * 9 / 16;
    const scale = Math.min(innerWidth / resolution, innerHeight / height);
    stage.style.width = `${resolution}px`;
    stage.style.height = `${height}px`;
    stage.style.transform = `scale(${scale})`;
    hud.style.transform = `scale(${resolution / 1920})`;
    // Align the centered viewport to device pixels, including letterboxing.
    const ratio = devicePixelRatio || 1;
    const x = Math.round((innerWidth - resolution * scale) / 2 * ratio) / ratio;
    const y = Math.round((innerHeight - height * scale) / 2 * ratio) / ratio;
    stage.style.position = 'absolute';
    stage.style.left = `${x}px`;
    stage.style.top = `${y}px`;
    stage.style.transformOrigin = 'top left';
  }

  function linesFor(original, translation, mode) {
    if (mode === 'original') return [original];
    if (mode === 'translation') return [translation];
    if (original === translation) return [original];
    return window.demo.order === 'original' ? [original, translation] : [translation, original];
  }

  function prepareKaraoke(paragraph, text) {
    // Keep Maple's measured Han advances and the browser's natural line breaking.
    setText(paragraph, text);
    const tokens = [];
    for (const node of Array.from(paragraph.childNodes)) {
      if (node.nodeType === Node.ELEMENT_NODE) {
        const ink = node.firstElementChild;
        ink.classList.add('lyric-token');
        tokens.push(ink);
        continue;
      }
      const fragment = document.createDocumentFragment();
      for (const part of node.textContent.match(/\p{Script=Han}|[\p{L}\p{N}]+(?:['’][\p{L}\p{N}]+)*|[^\p{L}\p{N}]+/gu) || []) {
        if (!/[\p{L}\p{N}]/u.test(part)) {
          fragment.append(document.createTextNode(part));
          continue;
        }
        const token = document.createElement('span');
        token.className = 'lyric-token';
        token.textContent = part;
        fragment.append(token);
        tokens.push(token);
      }
      node.replaceWith(fragment);
    }
    // Stable differences in duration make both languages share one phrase clock.
    const weights = tokens.map((token, index) => {
      const word = token.textContent;
      const code = word.codePointAt(0);
      return .65 + ((code + index * 7) % 11) / 10 + Math.min(word.length, 9) * .09;
    });
    const total = weights.reduce((sum, weight) => sum + weight, 0);
    let cursor = 0;
    return tokens.map((element, index) => {
      const start = cursor / total;
      cursor += weights[index];
      return { element, start, end: cursor / total, fill: 0 };
    });
  }

  function renderLyrics() {
    const language = window.demo.lang;
    track.replaceChildren();
    lyricRows = [];
    // Two copies permit a seamless wrap back into the original sequence.
    for (let index = 0; index < lyrics.length * 2; index++) {
      const line = lyrics[index % lyrics.length];
      const row = document.createElement('div');
      row.className = 'lyric-row';
      track.append(row);
      const tokens = [];
      const translation = language === 'zh-TW' ? line[2] : language === 'en' ? line[0] : line[1];
      for (const text of linesFor(line[0], translation, window.demo.lyrics)) {
        const paragraph = document.createElement('p');
        row.append(paragraph);
        tokens.push(...prepareKaraoke(paragraph, text));
      }
      lyricRows.push({ element: row, tokens });
    }
  }

  function renderLyricOptions(text) {
    const theme = ['sunset', 'tide', 'neon', 'mono'].includes(window.demo.theme) ? window.demo.theme : 'sunset';
    lyricsPanel.dataset.theme = theme;
    lyricsPanel.classList.toggle('karaoke', window.demo.karaoke !== false);
    lyricsPanel.setAttribute('aria-label', text.lyricsTitle);
    const width = Number(window.demo.progressWidth);
    progressRow.style.width = `${Number.isFinite(width) ? Math.max(45, Math.min(100, width)) : 65}%`;
    progressRow.hidden = !window.demo.showProgress;
    progressRow.classList.toggle('hide-time', window.demo.showTime === false);
    progressRail.setAttribute('aria-label', text.playbackProgress);
  }

  function updateLyrics(elapsed, animate = true) {
    // One persistent clock survives every settings change and font/layout refresh.
    const phraseTime = elapsed + 2200;
    const cycle = Math.floor(phraseTime / 6200);
    const phase = phraseTime % 6200;
    const logicalLine = 3 + cycle % lyrics.length;
    // Scroll into the second copy, then rebase at the same visual position.
    const wrapping = cycle > 0 && cycle % lyrics.length === 0;
    const nextLine = logicalLine + (wrapping && phase < 1450 ? lyrics.length : 0);
    if (nextLine !== activeLine || !animate) {
      const rebasing = nextLine === activeLine - lyrics.length;
      activeLine = nextLine;
      positionLyrics(animate && !rebasing);
    }
    if (window.demo.karaoke !== false) {
      // Lead-in and tail leave a small breath around each phrase.
      const progress = Math.max(0, Math.min(1, (phase - 220) / 5540));
      for (const token of lyricRows[activeLine].tokens) {
        const fill = Math.max(0, Math.min(1, (progress - token.start) / (token.end - token.start)));
        const hundredths = Math.round(fill * 10000);
        if (token.fill === hundredths) continue;
        token.fill = hundredths;
        token.element.style.setProperty('--token-fill', `${hundredths / 100}%`);
      }
    }
    const position = (102000 + elapsed) % 208000;
    if (window.demo.showProgress) {
      progressFill.style.transform = `scaleX(${position / 208000})`;
      const seconds = Math.floor(position / 1000);
      if (seconds !== displayedSecond) {
        displayedSecond = seconds;
        songTime.textContent = `${String(Math.floor(seconds / 60)).padStart(2, '0')}:${String(seconds % 60).padStart(2, '0')}`;
        progressRail.setAttribute('aria-valuenow', String(seconds));
        progressRail.setAttribute('aria-valuetext', `${songTime.textContent} / 03:28`);
      }
    }
  }

  function positionLyrics(animate) {
    const row = track.children[activeLine];
    if (!row) return;
    track.classList.toggle('instant', !animate);
    Array.from(track.children).forEach((item, index) => item.classList.toggle('active', index === activeLine));
    const position = Math.round(159 - row.offsetTop - row.offsetHeight / 2);
    track.style.transform = `translateY(${position}px)`;
    if (!animate) {
      void track.offsetHeight;
      track.classList.remove('instant');
    }
  }

  function renderPed(elapsed) {
    const { x, y } = pedOverride || defaultAnchor;
    const visible = pedOverride ? pedOverride.visible !== false : elapsed % 24000 < 15000;
    const located = visible && Number.isFinite(x) && Number.isFinite(y)
      && x > .02 && x < .98 && y > .08 && y < .92;
    const atHead = window.demo.ped !== 'bottom' && located;
    const fallback = window.demo.ped === 'bottom' || (window.demo.ped === 'auto' && !located);
    if (atHead) {
      const left = Math.round(x * 1920);
      const top = Math.round(y * 1080);
      if (left !== pedX) pedCaption.style.left = `${left}px`;
      if (top !== pedY) pedCaption.style.top = `${top}px`;
      pedX = left;
      pedY = top;
    }
    const state = atHead ? 'head' : fallback ? 'bottom' : 'hidden';
    if (state !== pedVisible) {
      pedCaption.hidden = !atHead;
      pedFallback.hidden = !fallback;
      pedVisible = state;
      window.dispatchEvent(new CustomEvent('demopedstate', { detail: { state, located } }));
    }
  }

  // Normalized scene coordinates, e.g. setDemoPedAnchor({ x: .43, y: .57, visible: true }).
  // Pass null to resume the 15 s located / 9 s lost demonstration.
  window.setDemoPedAnchor = function (anchor) {
    pedOverride = anchor ? { ...anchor } : null;
    renderPed(performance.now() - started);
  };

  function render() {
    const text = localCopy();
    document.documentElement.lang = window.demo.lang;
    document.querySelectorAll('[data-copy]').forEach(element => setText(element, text[element.dataset.copy] || ''));
    document.getElementById('openSettings').setAttribute('aria-label', text.settings);
    document.getElementById('dispatch').setAttribute('aria-label', text.dispatchTitle);
    document.getElementById('dispatch').classList.toggle('mica', Boolean(window.demo.mica));
    pedCaption.dataset.background = window.demo.pedBackground === 'soft' ? 'soft' : 'none';
    const pedOpacity = Number(window.demo.pedOpacity);
    pedCaption.style.setProperty('--ped-opacity', String((Number.isFinite(pedOpacity) ? Math.max(10, Math.min(60, pedOpacity)) : 30) / 100));
    const radio = document.getElementById('radioLines');
    radio.replaceChildren();
    for (const line of linesFor(originalRadio, text.radioTranslation, window.demo.bottom)) {
      const paragraph = document.createElement('p');
      radio.append(paragraph);
      setText(paragraph, line);
    }
    fitStage();
    renderLyrics();
    renderLyricOptions(text);
    const elapsed = performance.now() - started;
    updateLyrics(elapsed, false);
    renderPed(elapsed);
  }

  function tick() {
    const elapsed = performance.now() - started;
    updateLyrics(elapsed);
    renderPed(elapsed);
    requestAnimationFrame(tick);
  }

  window.addEventListener('demochange', render);
  window.addEventListener('resize', fitStage);
  window.addEventListener('keydown', event => {
    if (event.key === 'F2') {
      event.preventDefault();
      document.getElementById('openSettings').click();
    }
  });
  render();
  document.fonts.ready.then(() => { glyphMetrics.clear(); render(); });
  document.fonts.addEventListener('loadingdone', () => { glyphMetrics.clear(); render(); });
  requestAnimationFrame(tick);
})();
