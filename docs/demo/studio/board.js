(() => {
  const board = document.getElementById('board');
  if (!board) return;
  const icon = (body, name) => `<svg class="intel-icon intel-icon--${name}" viewBox="0 0 32 32" fill="none" aria-hidden="true">${body}</svg>`;
  const pin = icon('<path d="M16 29s11-12.1 11-18A11 11 0 0 0 5 11c0 5.9 11 18 11 18Z"/><circle cx="16" cy="11" r="3.5" fill="currentColor" stroke="none"/>', 'pin');
  const person = icon('<circle cx="16" cy="8" r="6"/><path d="M4 29v-2c0-6 4.3-9 12-9s12 3 12 9v2M9 23h14"/>', 'person');
  const beacon = icon('<path d="M5 27h22l-2-12c-.7-5-4-7-9-7s-8.3 2-9 7L5 27ZM2 29h28M16 2v-4M3 7 0 4M29 7l3-3"/>', 'unit');
  board.innerHTML = `
    <section class="intel-card" aria-label="追捕情报">
      <div class="intel-status"><span class="intel-dot" aria-hidden="true"></span><strong>确认目击</strong><time>2 秒前</time></div>
      <div class="intel-place">${pin}<span>罪恶海滩 · 海洋大道 · 向北步行</span></div>
      <span class="intel-threat">持械</span>
      <div class="intel-divider intel-divider--first"></div>
      <div class="intel-person">${person}<strong>1 名嫌疑人 · 男性 · 中等身材</strong></div>
      <div class="intel-clothing"><span><i class="intel-swatch intel-swatch--dark"></i>深色短袖</span><span><i class="intel-swatch intel-swatch--blue"></i>蓝色牛仔裤</span></div>
      <div class="intel-divider intel-divider--second"></div>
      <div class="intel-unit">${beacon}<span>巡逻车 · 正在接近 · 北侧</span><time>3 秒前</time></div>
    </section>
    <section class="intel-backup" aria-label="增援通报"><svg viewBox="0 0 32 32" aria-hidden="true"><circle cx="16" cy="16" r="16" fill="#ed4852"/><path d="M16 7v11" stroke="white" stroke-width="2.8" stroke-linecap="round"/><circle cx="16" cy="24" r="1.7" fill="white"/></svg><strong>请求增援</strong><span>海洋大道北段</span></section>`;
})();
