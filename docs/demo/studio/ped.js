/* Original SVG artwork; no outside assets. One caption at a time in every mode. */
(() => {
  const layout = document.querySelector('#layout');
  const caption = document.querySelector('#ped');
  if (!layout || !caption) return;
  const ns = 'http://www.w3.org/2000/svg';
  const people = document.createElementNS(ns, 'svg');
  people.setAttribute('viewBox', '0 0 1440 810');
  people.setAttribute('aria-hidden', 'true');
  people.classList.add('ped-people');
  people.innerHTML = `
  <g class="ped-person first">
    <ellipse class="ped-shadow" cx="0" cy="0" rx="23" ry="5"/>
    <g class="ped-body">
      <path class="ped-limb back" d="M-12-45L-8-23-17-4-12 0-5-3 5-25 3-47Z" fill="#111d2c"/>
      <path class="ped-limb" d="M-2-47L5-24 12-5 22-2 23 2 10 3 5-2-8-26-14-45Z" fill="#172433"/>
      <path class="ped-limb back" d="M8-77L17-61 26-53 23-49 11-57 1-72Z" fill="#25303b"/>
      <path d="M-6-86L5-87 12-77 13-57 7-43-15-45-18-64-14-78Z" fill="#172b3b"/>
      <path d="M-4-90L3-91 6-83-5-80Z" fill="#5b4a49"/>
      <path d="M-10-101Q-2-109 6-102L9-94 6-87-3-86-9-92Z" fill="#715b55"/>
      <path d="M-11-99Q-9-109 1-108Q11-107 10-98L5-99 1-102-5-98-8-92-11-94Z" fill="#13202e"/>
      <path class="ped-limb" d="M-13-78L-20-64-19-48-14-46-13-62-4-74Z" fill="#1d3141"/>
      <path class="ped-edge" d="M-10-102Q-3-109 4-104M-13-77L-17-64M4-83L11-76 12-60M7-43L10-29"/>
      <path d="M-8-78L7-62 4-52-12-57Z" fill="#101f2f"/>
      <path d="M-9-80L10-58" stroke="#52636a" stroke-width="2"/>
    </g>
  </g>
  <g class="ped-person second">
    <ellipse class="ped-shadow" cx="0" cy="0" rx="21" ry="4"/>
    <g class="ped-body">
      <path class="ped-limb back" d="M-10-45L-3-25-12-4-7 0 1-4 9-25 3-45Z" fill="#19202d"/>
      <path class="ped-limb" d="M0-45L4-24 12-4 20-2 21 2 10 3 4-2-7-24-12-44Z" fill="#252735"/>
      <path class="ped-limb back" d="M9-74L15-59 23-54 21-50 10-55 1-69Z" fill="#64514e"/>
      <path d="M-9-80L3-83 13-73 12-58 8-43-14-44-16-61Z" fill="#62555a"/>
      <path d="M-4-87L2-88 4-79-5-77Z" fill="#79605a"/>
      <path d="M-8-100Q0-106 7-99L9-91 5-84-3-84-9-91Z" fill="#8c7063"/>
      <path d="M-10-95Q-14-108-1-108Q11-107 9-96L4-100-3-98-6-88-10-84-15-88Z" fill="#272335"/>
      <path class="ped-limb" d="M-12-75L-19-61-17-48-12-48-12-59-5-70Z" fill="#776364"/>
      <path d="M-12-59L-22-54-21-39-9-40Z" fill="#192b37"/>
      <path class="ped-edge" d="M-8-103Q0-109 6-102M4-80L11-73M-12-75L-18-62M7-43L10-29"/>
    </g>
  </g>`;
  layout.insertBefore(people, layout.firstChild);
  const actors = [...people.querySelectorAll('.ped-person')];
  const lines = [
    [0, '海边的风真舒服。'], [1, '再往前走一小段吧。'],
    [0, '那边好像有家咖啡店。'], [1, '等一下，我拍张照片。'],
    [0, '我去路口看看。'], [0, '这边走，灯还亮着。'],
    [1, '听见了，马上就来。'], [0, '走吧，沿着海岸回家。']
  ];
  const reduced = matchMedia('(prefers-reduced-motion: reduce)');
  let state = { ped: 'head' }, lastLine = -1, playhead = 0;
  const clamp = (x, lo, hi) => Math.max(lo, Math.min(hi, x));
  function draw() {
    const t = ((playhead % 32) + 32) % 32;
    const index = Math.floor(t / 4), [speaker, text] = lines[index];
    let departure = 0;
    if (t >= 16 && t < 20) departure = Math.min(1, (t - 16) / 2.6);
    else if (t >= 20 && t < 28) departure = 1;
    else if (t >= 28) departure = 1 - Math.min(1, (t - 28) / 2.7);
    const sway = reduced.matches ? 0 : Math.sin(t * Math.PI / 16) * 12;
    const positions = [[238 + sway - departure * 365, 700], [318 + sway, 710]];
    actors.forEach((actor, i) => {
      actor.setAttribute('transform', `translate(${positions[i][0].toFixed(2)} ${positions[i][1]})`);
      actor.style.setProperty('--ped-phase', -(t + (i ? .3 : 0)) + 's');
      actor.classList.toggle('speaking', i === speaker && state.ped !== 'off');
    });
    if (lastLine !== index) { caption.textContent = text; lastLine = index; }
    const [x, foot] = positions[speaker];
    const outside = x < 20 || x > 1420;
    caption.hidden = state.ped === 'off';
    caption.classList.toggle('ped-bottom', state.ped === 'bottom');
    caption.classList.toggle('ped-outside', state.ped === 'head' && outside);
    /* Half the measured label width plus a 3% safe inset keeps edge captions whole. */
    const scene = layout.closest('.scene');
    const stageWidth = scene?.clientWidth || 1440;
    const halfWidth = caption.offsetWidth / stageWidth * 50;
    caption.style.setProperty('--ped-left', clamp(x / 14.4, halfWidth + 3, 97 - halfWidth) + '%');
    caption.style.setProperty('--ped-top', (foot - 119) / 8.1 + '%');
  }
  window.updatePed = d => { state = { ...state, ...d }; draw(); };
  window.paintPed = t => { if (Number.isFinite(t)) playhead = t; draw(); };
  caption.setAttribute('aria-live', 'polite');
  caption.setAttribute('aria-atomic', 'true');
  window.updatePed(window.demo || state);
})();
