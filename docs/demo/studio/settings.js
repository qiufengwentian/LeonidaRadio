(() => {
  'use strict';
  const defaults = { mode: 'a', reverse: false, language: 'both', sweep: true, originalOnly: false, color: 'auto', info: true, gap: -4, scale: .7, hud: true, mica: false, ped: 'head', radio: 'zh', police: 'zh', board: true };
  const icons = {
    general: '<rect x="4" y="4" width="16" height="16" rx="4"/><path d="M8 9h8M8 15h8M10 7v4m4 2v4"/>',
    lyrics: '<path d="M9 17V5l11-2v12M9 8l11-2"/><ellipse cx="6" cy="17" rx="3" ry="2"/><ellipse cx="17" cy="15" rx="3" ry="2"/>',
    radio: '<rect x="3" y="8" width="18" height="13" rx="3"/><path d="m6 8 12-5M6 12h5M6 16h3"/><circle cx="16" cy="15" r="3"/>',
    board: '<path d="m12 3 8 4v6c0 4-8 8-8 8s-8-4-8-8V7zM8 12h8m-4-4v8"/>',
    ped: '<circle cx="12" cy="6" r="3"/><path d="M6 21v-5a6 6 0 0 1 12 0v5M9 21v-4m6 4v-4"/>',
    font: '<path d="m4 19 6-14 6 14M6 14h8m3-4h5m-2.5 0v9"/>',
    close: '<path d="m6 6 12 12M18 6 6 18"/>',
    reset: '<path d="M4 10a8 8 0 1 1 1 8M4 4v6h6"/>',
    check: '<path d="m5 12 4 4L19 6"/>'
  };
  const svg = name => `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.55" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">${icons[name] || icons.general}</svg>`;
  const pages = [ ['general', '常规', '让字幕融入你的世界'], ['lyrics', '歌词', '每一句，都恰到好处'], ['radio', '电台', '不错过城市里的声音'], ['board', '战术板', '保持清晰，掌握现场'], ['ped', '行人', '让街头对话自然发生'], ['font', '字体与排版', '找到舒服的阅读节奏'] ];
  let active = 'general', lastFocus;
  let position;
  try { const saved=JSON.parse(localStorage.getItem('leonida-settings-position')); if(Number.isFinite(saved?.x)&&Number.isFinite(saved?.y))position=saved; } catch {}
  const state = () => ({ ...defaults, ...window.demo });
  const root = () => document.getElementById('settings');
  const emit = patch => {
    if (typeof window.setDemo === 'function') window.setDemo(patch);
    else window.demo = { ...state(), ...patch };
    const status = root()?.querySelector('.st-save');
    if (status) status.innerHTML = `${svg('check')}已自动保存`;
  };
  const toggle = (key, title, description) => `<div class="st-row"><div><label for="st-${key}">${title}</label><p>${description}</p></div><input class="st-switch" id="st-${key}" type="checkbox" data-key="${key}" ${state()[key] ? 'checked' : ''} aria-label="${title}"></div>`;
  const select = (key, title, description, choices) => `<div class="st-row"><div><label for="st-${key}">${title}</label><p>${description}</p></div><select id="st-${key}" data-key="${key}">${choices.map(([value, text]) => `<option value="${value}" ${String(state()[key]) === value ? 'selected' : ''}>${text}</option>`).join('')}</select></div>`;
  const languages = [['zh','仅中文'], ['en','仅原文'], ['both','双语'], ['off','关闭']];
  const range = (key,title,description,min,max,step,suffix='') => `<div class="st-row st-range-row"><div><label for="st-${key}">${title}</label><p>${description}</p></div><div class="st-slider"><output for="st-${key}">${state()[key]}${suffix}</output><input id="st-${key}" type="range" data-key="${key}" min="${min}" max="${max}" step="${step}" value="${state()[key]}" data-suffix="${suffix}" aria-label="${title}"></div></div>`;
  const group = (title,content) => `<h3 class="st-group-label">${title}</h3><div class="st-group">${content}</div>`;
  const keys = {general:['hud','scale'],lyrics:['mode','reverse','language','sweep','originalOnly','color','info','gap'],radio:['radio'],board:['police','board','mica'],ped:['ped'],font:['gap','scale']};
  const colors=[['auto','自动'],['#8de8ce','薄荷青'],['#f6cf83','暖金'],['#ff89bc','霓虹粉'],['#8acbff','天空蓝'],['#ffffff','纯白']];
  const colorValue=()=>/^#[0-9a-f]{6}$/i.test(state().color)?state().color.toLowerCase():'#8de8ce';
  function colorControl() {
    return `<div class="st-row st-color-row"><label>高亮颜色</label><div class="st-colors" role="group" aria-label="歌词高亮颜色">${colors.map(([value,label])=>`<button class="st-swatch ${state().color?.toLowerCase()===value?'is-selected':''}" data-color="${value}" title="${label}" aria-label="${label}" aria-pressed="${state().color?.toLowerCase()===value}" style="--swatch:${value==='auto'?'conic-gradient(#8de8ce,#8acbff,#ff89bc,#f6cf83,#8de8ce)':value}">${value==='auto'?'<span>自动</span>':''}</button>`).join('')}<label class="st-custom-color" title="自定义颜色">自定义<input type="color" id="st-custom-color" value="${colorValue()}" aria-label="自定义歌词高亮颜色"></label></div></div>`;
  }
  function sweepControl() {
    const value=!state().sweep?'off':state().originalOnly?'original':'both';
    return `<div class="st-row"><label for="st-sweep-mode">逐词扫亮</label><select id="st-sweep-mode">${[['both','双语'],['original','仅原文'],['off','关闭']].map(([key,label])=>`<option value="${key}" ${key===value?'selected':''}>${label}</option>`).join('')}</select></div>`;
  }
  function body() {
    switch(active) {
      case 'general': return group('预览与显示',toggle('hud','全布局预览','同时展示各类字幕，关闭窗口查看效果。') + range('scale','歌词缩放','',.5,1,.05,'×'));
      case 'lyrics': return '<div class="st-mini-preview"><span>NEON NIGHTS</span><strong>霓虹落在你肩头</strong><small>Neon falls upon your shoulder</small><i></i></div>' + group('歌词布局',select('mode','显示样式','',[['a','右侧 · 沉浸歌词'],['b','右侧 · 游戏 HUD']])+select('language','歌词语言','',languages.filter(x=>x[0]!=='off'))+toggle('reverse','原文在上','关闭时中文在上。')) + group('播放细节',sweepControl()+colorControl()+toggle('info','歌曲信息','歌名、歌手及电台。')+range('gap','中文字距','',-6,0,.25,' px'));
      case 'radio': return group('电台字幕',select('radio','显示语言','DJ、广告与电台对白。',languages));
      case 'board': return group('战术板',toggle('board','显示战术板','在左上角汇总本轮追捕情报。')+toggle('mica','云母面板','关闭时使用经典样式，开启后使用磨砂面板。')) + group('中下警频字幕',select('police','警频语言','在画面中下区域显示警用电台的当前对白。',languages)) + '<div class="st-note">战术板汇总追捕情报；警频字幕逐句显示当前通报。</div>';
      case 'ped': return group('行人对白',select('ped','显示位置','头顶字幕跟随说话者。',[['head','行人头顶'],['bottom','画面底部'],['off','关闭']]));
      case 'font': return group('字体', '<div class="st-row"><label>首选字体</label><span class="st-font-name">Maple</span></div><div class="st-type-sample">霓虹落在你肩头<small>Neon falls upon your shoulder.</small></div>') + group('排版',range('scale','歌词缩放','',.5,1,.05,'×')+range('gap','中文字距','',-6,0,.25,' px'));
    }
  }
  function place(save=false) {
    const el=root(); if(!el||el.hidden)return;
    const bounds=el.getBoundingClientRect();
    const x=Math.max(8,Math.min(position?.x??bounds.left,window.innerWidth-bounds.width-8));
    const y=Math.max(8,Math.min(position?.y??bounds.top,window.innerHeight-bounds.height-8));
    el.style.left=`${x}px`;el.style.top=`${y}px`;el.style.right='auto';el.style.bottom='auto';
    if(position||save)position={x,y};
    if(save)try{localStorage.setItem('leonida-settings-position',JSON.stringify(position));}catch{}
  }
  function makeDraggable(el) {
    const bar=el.querySelector('.st-titlebar');
    bar.title='拖动移动设置窗口';
    bar.onpointerdown=e=>{
      if(e.button!==0||e.target.closest('button'))return;
      const bounds=el.getBoundingClientRect();
      const dx=e.clientX-bounds.left,dy=e.clientY-bounds.top;
      bar.setPointerCapture(e.pointerId);
      el.classList.add('is-dragging');
      const move=event=>{position={x:event.clientX-dx,y:event.clientY-dy};place();};
      const end=event=>{
        bar.removeEventListener('pointermove',move);bar.removeEventListener('pointerup',end);bar.removeEventListener('pointercancel',end);bar.removeEventListener('lostpointercapture',end);
        if(bar.hasPointerCapture(event.pointerId))bar.releasePointerCapture(event.pointerId);
        el.classList.remove('is-dragging');place(true);
      };
      bar.addEventListener('pointermove',move);bar.addEventListener('pointerup',end);bar.addEventListener('pointercancel',end);bar.addEventListener('lostpointercapture',end);
      e.preventDefault();
    };
  }
  function syncColor() {
    const el=root(),color=state().color;
    el.querySelectorAll('[data-color]').forEach(button=>{
      const selected=button.dataset.color===color?.toLowerCase();button.classList.toggle('is-selected',selected);button.setAttribute('aria-pressed',selected);
    });
    const preview=el.querySelector('.st-mini-preview');if(preview)preview.style.setProperty('--lyric-preview',colorValue());
    const custom=el.querySelector('#st-custom-color');if(custom)custom.value=colorValue();
    el.querySelector('.st-custom-color')?.classList.toggle('is-selected',color!=='auto'&&!colors.some(([value])=>value===color?.toLowerCase()));
  }
  function render() {
    const el=root(); if(!el)return;
    const page=pages.find(p=>p[0]===active);
    el.innerHTML=`<section class="st-window" role="dialog" aria-modal="false" aria-labelledby="st-title"><header class="st-titlebar"><span class="st-appmark">L<span>R</span></span><span>Leonida Radio <b>设置</b></span><button class="st-icon-btn st-close" aria-label="关闭设置">${svg('close')}</button></header><div class="st-layout"><aside class="st-sidebar"><div class="st-sidebar-caption">你的聆听方式</div><nav aria-label="设置分类">${pages.map(p=>`<button data-page="${p[0]}" class="st-nav ${p[0]===active?'is-active':''}" ${p[0]===active?'aria-current="page"':''}>${svg(p[0])}<span>${p[1]}</span></button>`).join('')}</nav><div class="st-live"><i></i>实时生效</div></aside><main class="st-content"><div class="st-page-heading"><span class="st-eyebrow">PERSONALIZE YOUR FREQUENCY</span><h2 id="st-title">${page[1]}</h2><p>${page[2]}</p></div>${body()}<button class="st-reset">${svg('reset')}重置本组设置</button></main></div><footer class="st-footer"><span class="st-save">${svg('check')}设置自动保存</span><span>播放仍在继续</span></footer></section>`;
    el.querySelector('.st-close').onclick=window.closeSettings;
    el.querySelectorAll('[data-page]').forEach(button=>button.onclick=()=>{active=button.dataset.page;render();el.querySelector(`[data-page="${active}"]`).focus();});
    el.querySelectorAll('[data-key]').forEach(input=>{
      const update=()=>{
        const value=input.type==='checkbox'?input.checked:input.type==='range'?Number(input.value):input.value;
        emit({[input.dataset.key]:value});
        if(input.type==='range')input.previousElementSibling.value=`${value}${input.dataset.suffix}`;
      };
      input.addEventListener(input.type==='range'?'input':'change',update);
    });
    el.querySelectorAll('[data-color]').forEach(button=>button.onclick=()=>{emit({color:button.dataset.color});syncColor();});
    el.querySelector('#st-custom-color')?.addEventListener('input',event=>{emit({color:event.target.value});syncColor();});
    el.querySelector('#st-sweep-mode')?.addEventListener('change',event=>{emit({sweep:event.target.value!=='off',originalOnly:event.target.value==='original'});});
    el.querySelector('.st-reset').onclick=()=>{emit(Object.fromEntries(keys[active].map(k=>[k,defaults[k]])));render();};
    makeDraggable(el);syncColor();place();
  }
  window.openSettings=()=>{const el=root();if(!el)return;if(!el.hidden)return;lastFocus=document.activeElement;render();el.hidden=false;place();el.querySelector('.st-close').focus();};
  window.closeSettings=()=>{const el=root();if(el)el.hidden=true;if(lastFocus?.isConnected)lastFocus.focus();};
  document.addEventListener('keydown',e=>{if(e.key==='Escape'&&root()&&!root().hidden){e.stopPropagation();window.closeSettings();}});
  window.addEventListener('resize',()=>place());
})();
