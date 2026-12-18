'use strict';
const { test, expect } = require('./fixtures');
const {
  ACTIVE, closeSettings, expectBoxNear, openSettings, parseClipRight, right, seek, setDemo,
} = require('./helpers');

test('D02 暂停后切 B 样式、交换双语与单语：时间不跳、右缘对齐、单语隐藏另一行', async ({ app: page }) => {
  await seek(page, 9.85);
  await page.locator('[data-mode="b"]').click();
  await seek(page, 9.85); // 结束样式切换的过渡
  await expect(page.locator('#seek')).toHaveValue('9.85');
  await expect(page.locator(ACTIVE + '.line.zh .base')).toHaveText('霓虹落在你肩头');
  const zhLine = page.locator(ACTIVE + '.line.zh');
  const enLine = page.locator(ACTIVE + '.line.en');
  let zh = await zhLine.boundingBox();
  let en = await enLine.boundingBox();
  expect(zh.y).toBeLessThan(en.y); // 中文在上
  expect(Math.abs(right(zh) - right(en))).toBeLessThan(2); // 两行右缘一致

  await page.locator('#swap').click();
  await expect(page.locator('.scene')).toHaveClass(/\breverse\b/);
  zh = await zhLine.boundingBox();
  en = await enLine.boundingBox();
  expect(en.y).toBeLessThan(zh.y); // 交换后原文在上
  expect(Math.abs(right(zh) - right(en))).toBeLessThan(2);
  await expect(page.locator('#seek')).toHaveValue('9.85');

  await openSettings(page, 'lyrics');
  await page.selectOption('#st-language', 'zh');
  await expect(page.locator(ACTIVE + '.line.en')).toBeHidden();
  await expect(page.locator(ACTIVE + '.line.zh')).toBeVisible();
  await expect(page.locator('#seek')).toHaveValue('9.85');

  // 还原歌词组的顺序与语言，再确认恢复默认顺序
  await page.locator('#st-reverse').uncheck();
  await page.selectOption('#st-language', 'both');
  await closeSettings(page);
  await expect(page.locator(ACTIVE + '.line.en')).toBeVisible();
  zh = await zhLine.boundingBox();
  en = await enLine.boundingBox();
  expect(zh.y).toBeLessThan(en.y);
});

test('D03 逐词扫亮：双语/仅原文/关闭、无重影、关闭后逐句换行与高亮颜色', async ({ app: page }) => {
  await page.locator('[data-mode="b"]').click();
  await seek(page, 9.85);
  const zhSung = page.locator(ACTIVE + '.line.zh .sung');
  const enSung = page.locator(ACTIVE + '.line.en .sung');

  // 双语扫词：base 与 sung 同框、每行仅一个 sung 图层，中英各自推进
  for (const lang of ['zh', 'en']) {
    const base = await page.locator(ACTIVE + '.line.' + lang + ' .base').boundingBox();
    const sung = await page.locator(ACTIVE + '.line.' + lang + ' .sung').boundingBox();
    expectBoxNear(sung, base, 1, 'D03 扫词图层');
    await expect(page.locator(ACTIVE + '.line.' + lang + ' .sung')).toHaveCount(1);
  }
  const zh1 = parseClipRight(await zhSung.evaluate(el => getComputedStyle(el).clipPath));
  const en1 = parseClipRight(await enSung.evaluate(el => getComputedStyle(el).clipPath));
  expect(zh1).toBeGreaterThan(0);
  expect(zh1).toBeLessThan(100);
  expect(en1).toBeGreaterThan(0);
  expect(en1).toBeLessThan(100);
  await seek(page, 11.2);
  const zh2 = parseClipRight(await zhSung.evaluate(el => getComputedStyle(el).clipPath));
  const en2 = parseClipRight(await enSung.evaluate(el => getComputedStyle(el).clipPath));
  expect(zh2).toBeLessThan(zh1);
  expect(en2).toBeLessThan(en1);

  await openSettings(page, 'lyrics');
  await page.selectOption('#st-sweep-mode', 'original');
  await expect(zhSung).toBeHidden();
  await expect(enSung).toBeVisible();
  await page.selectOption('#st-sweep-mode', 'off');
  await expect(zhSung).toBeHidden();
  await expect(enSung).toBeHidden();
  await expect(page.locator('.scene')).toHaveClass(/\bsteady\b/);
  await seek(page, 13.2);
  await expect(page.locator(ACTIVE + '.line.zh .base')).toHaveText('车灯吻过海岸线'); // 关闭扫词仍逐句换行

  // 回到双语扫词并更换高亮颜色
  await page.selectOption('#st-sweep-mode', 'both');
  await page.locator('[data-color="#ff89bc"]').click();
  await seek(page, 9.85);
  await expect(page.locator(ACTIVE + '.line.zh .sung')).toHaveCSS('color', 'rgb(255, 137, 188)');
  await expect(page.locator(ACTIVE + '.line.en .sung')).toHaveCSS('color', 'rgb(255, 137, 188)');
  await closeSettings(page);
});

test('F-01 回归：纯白等自定义高亮压暗参与扫词的未唱层，自动配色与例外路径不受影响', async ({ app: page }) => {
  await page.locator('[data-mode="b"]').click();
  await seek(page, 9.85);
  const zhBase = page.locator(ACTIVE + '.line.zh .base');
  const enBase = page.locator(ACTIVE + '.line.en .base');
  const zhSung = page.locator(ACTIVE + '.line.zh .sung');
  const enSung = page.locator(ACTIVE + '.line.en .sung');

  // 纯白高亮：扫词仍在推进，未唱层被压暗，与已唱亮白形成对比
  await setDemo(page, { color: '#ffffff', sweep: true, originalOnly: false, language: 'both' });
  await expect(page.locator('.scene')).toHaveClass(/\bcustom-highlight\b/);
  await expect(zhBase).toHaveCSS('opacity', '0.55');
  await expect(enBase).toHaveCSS('opacity', '0.55');
  await expect(zhSung).toHaveCSS('color', 'rgb(255, 255, 255)');
  const clip = parseClipRight(await zhSung.evaluate(el => getComputedStyle(el).clipPath));
  expect(clip).toBeGreaterThan(0);
  expect(clip).toBeLessThan(100);

  // 自动配色维持原样
  await setDemo(page, { color: 'auto' });
  await expect(page.locator('.scene')).not.toHaveClass(/\bcustom-highlight\b/);
  await expect(zhBase).toHaveCSS('opacity', '1');
  await expect(enBase).toHaveCSS('opacity', '1');

  // 仅原文：中文不参与扫词也不压暗
  await setDemo(page, { color: '#ffffff', originalOnly: true });
  await expect(zhBase).toHaveCSS('opacity', '1');
  await expect(enBase).toHaveCSS('opacity', '0.55');
  await expect(zhSung).toBeHidden();
  await expect(enSung).toBeVisible();

  // 关闭扫词：不压暗未唱层
  await setDemo(page, { originalOnly: false, sweep: false });
  await expect(zhBase).toHaveCSS('opacity', '1');
  await expect(enBase).toHaveCSS('opacity', '1');

  // 模式 A 的纯白同样可辨
  await setDemo(page, { mode: 'a', sweep: true, color: '#ffffff' });
  await seek(page, 9.85);
  await expect(zhBase).toHaveCSS('opacity', '0.55');
  await expect(enBase).toHaveCSS('opacity', '0.55');
});

test('暂停无漂移：等待期间进度/裁剪/时间不变，恢复播放后继续推进', async ({ app: page }) => {
  await seek(page, 9.85);
  const snapshot = () => page.evaluate(() => ({
    seek: document.querySelector('#seek').value,
    time: document.querySelector('footer.bar time').textContent,
    clip: getComputedStyle(document.querySelector('.verse[data-offset="0"] .line.zh .sung')).clipPath,
    text: document.querySelector('.verse[data-offset="0"] .line.zh .base').textContent,
  }));
  const before = await snapshot();
  await page.waitForTimeout(700);
  expect(await snapshot()).toEqual(before);

  await page.locator('#play').click(); // 继续播放
  await page.waitForTimeout(450);
  const resumed = await snapshot();
  expect(Number(resumed.seek)).toBeGreaterThan(Number(before.seek));
  await page.locator('#play').click(); // 再次暂停
  const pausedAgain = await snapshot();
  await page.waitForTimeout(300);
  expect(await snapshot()).toEqual(pausedAgain);
});
