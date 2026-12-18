'use strict';
const path = require('node:path');
const { readCmap } = require('./font-cmap');
const { rawTest, test, expect } = require('./fixtures');
const { ACTIVE, DEMO_URL, seek, setDemo } = require('./helpers');

const FONT_PATH = path.resolve(__dirname, '../../docs/demo/studio/Maple-demo.ttf');

test('字体缺字：Maple 子集覆盖全部样稿 Maple 文案（歌词/歌曲信息/各类字幕）', async ({ app: page }) => {
  const cps = readCmap(FONT_PATH);
  const seen = new Map();
  const collect = (source, text) => { for (const ch of text) { if (/\s/.test(ch)) continue; if (!seen.has(ch)) seen.set(ch, source); } };
  const verses = await page.evaluate(() => [...document.querySelectorAll('.lyrics .verse')].map(v => [...v.querySelectorAll('.line .base')].map(b => b.textContent)));
  verses.forEach((lines, i) => lines.forEach(t => collect('歌词行 ' + i, t)));
  collect('歌曲信息', await page.locator('#song').textContent());
  await setDemo(page, { radio: 'both', police: 'both', ped: 'head', hud: true });
  collect('电台字幕', await page.locator('#radio').textContent());
  collect('警频字幕', await page.locator('#police').textContent());
  for (const t of [2, 6, 10, 14, 18, 21, 25, 30]) {
    await seek(page, t);
    collect('行人字幕', await page.locator('#ped').textContent());
  }
  collect('行人画外标记', '画外 · '); // CSS ::before 的 content，同样使用 Maple

  const missing = [...seen.keys()].filter(ch => !cps.has(ch.codePointAt(0)));
  expect(missing, 'Maple 子集缺少这些样稿文字的字形').toEqual([]);
  expect(seen.size).toBeGreaterThan(100);

  // 子集外的字符由 monospace 回退渲染，不会变成零宽而消失
  const fallbackWidth = await page.evaluate(() => {
    const el = document.createElement('span');
    el.textContent = '龘';
    el.style.cssText = 'position:absolute;left:-9999px;top:0;font:30px Maple,monospace;visibility:hidden';
    document.body.append(el);
    const width = el.getBoundingClientRect().width;
    el.remove();
    return width;
  });
  expect(fallbackWidth).toBeGreaterThan(0);
});

rawTest('字体加载失败：回退等宽字体，字体失败后页面仍可暂停/寻址/切样式/换句', async ({ page }) => {
  const pageErrors = [];
  const failed = [];
  page.on('pageerror', e => pageErrors.push(e.message));
  page.on('requestfailed', r => failed.push(r.url()));
  await page.route('**/Maple-demo.ttf', route => route.abort());
  await page.goto(DEMO_URL);
  await page.waitForLoadState('load');
  await Promise.race([page.evaluate(() => document.fonts.ready.then(() => true)), page.waitForTimeout(3000)]);
  expect(failed.some(u => u.endsWith('/Maple-demo.ttf')), '字体请求应被拦截并失败').toBe(true);

  await page.locator('#play').click(); // 暂停
  await seek(page, 9.85);
  const line = page.locator(ACTIVE + '.line.zh .base');
  await expect(line).toBeVisible();
  await expect(line).toHaveText('霓虹落在你肩头');
  const box = await line.boundingBox();
  expect(box.width).toBeGreaterThan(100);
  expect(box.height).toBeGreaterThan(10);
  expect(await line.evaluate(el => getComputedStyle(el).fontFamily)).toMatch(/Maple.*monospace/);

  await page.locator('[data-mode="b"]').click();
  await seek(page, 13.2);
  await expect(page.locator(ACTIVE + '.line.zh .base')).toHaveText('车灯吻过海岸线');
  expect(pageErrors).toEqual([]);
});
