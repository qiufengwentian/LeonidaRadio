'use strict';
const { test, expect } = require('./fixtures');
const { center, closeSettings, openSettings, seek, setDemo } = require('./helpers');

for (const [width, height] of [[1920, 1080], [2560, 1440], [1100, 720]]) {
  test(`D09 浏览器视口 ${width}×${height}：舞台保持 16:9 且不溢出，中下字幕不碰撞，设置窗可滚动`, async ({ app: page }) => {
    await page.setViewportSize({ width, height });
    await page.waitForFunction(([w, h]) => innerWidth === w && innerHeight === h, [width, height]);
    await setDemo(page, { mode: 'b', hud: true, radio: 'both', police: 'both', ped: 'bottom' });
    await seek(page, 21);
    const m = await page.evaluate(() => {
      const rect = el => { const r = el.getBoundingClientRect(); return { x: r.x, y: r.y, width: r.width, height: r.height }; };
      return {
        iw: innerWidth, ih: innerHeight,
        scrollW: document.documentElement.scrollWidth, scrollH: document.documentElement.scrollHeight,
        scene: rect(document.querySelector('.scene')),
        bars: [...document.querySelectorAll('header.bar, footer.bar')].map(rect),
        ped: rect(document.querySelector('#ped')), radio: rect(document.querySelector('#radio')), police: rect(document.querySelector('#police')),
      };
    });
    expect(m.iw).toBe(width);
    expect(m.ih).toBe(height);
    expect(m.scrollW).toBeLessThanOrEqual(width + 1);
    expect(m.scrollH).toBeLessThanOrEqual(height + 1);
    expect(Math.abs(m.scene.width / m.scene.height - 16 / 9)).toBeLessThan(0.01);
    expect(m.scene.x).toBeGreaterThanOrEqual(0);
    expect(m.scene.y).toBeGreaterThanOrEqual(0);
    expect(m.scene.x + m.scene.width).toBeLessThanOrEqual(width + 0.5);
    expect(m.scene.y + m.scene.height).toBeLessThanOrEqual(height + 0.5);
    for (const bar of m.bars) expect(Math.abs(bar.width - m.scene.width)).toBeLessThan(1);
    // 中下三块字幕仍上下排列且水平居中（随舞台等比缩放）
    expect(m.ped.y + m.ped.height).toBeLessThan(m.radio.y);
    expect(m.radio.y + m.radio.height).toBeLessThan(m.police.y);
    expect(Math.abs(center(m.ped) - center(m.radio))).toBeLessThan(2);

    // 设置窗在视口内；歌词页内容可滚动到底部并触达「重置本组设置」
    await openSettings(page, 'lyrics');
    const win = await page.locator('.st-window').boundingBox();
    expect(win.x).toBeGreaterThanOrEqual(0);
    expect(win.y).toBeGreaterThanOrEqual(0);
    expect(win.x + win.width).toBeLessThanOrEqual(width + 0.5);
    expect(win.y + win.height).toBeLessThanOrEqual(height + 0.5);
    const metrics = await page.locator('.st-content').evaluate(el => ({ sh: el.scrollHeight, ch: el.clientHeight }));
    expect(metrics.sh).toBeGreaterThan(metrics.ch);
    await page.locator('.st-content .st-reset').scrollIntoViewIfNeeded();
    const reset = await page.locator('.st-content .st-reset').boundingBox();
    expect(reset.y).toBeGreaterThanOrEqual(win.y);
    expect(reset.y + reset.height).toBeLessThanOrEqual(win.y + win.height + 0.5);
    await closeSettings(page);
  });
}
