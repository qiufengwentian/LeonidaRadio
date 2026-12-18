'use strict';
const { test, expect } = require('./fixtures');
const { closeSettings, openSettings, reloadPaused, setRange } = require('./helpers');

test('D01 常规与字体页缩放 0.7×（0.5–1.0，步长 0.05），中文字距基准 -4px', async ({ app: page }) => {
  await openSettings(page);
  for (const id of ['general', 'font']) {
    await page.locator(`#settings [data-page="${id}"]`).click();
    const range = await page.locator('#st-scale').evaluate(s => [s.min, s.max, s.step, s.value].map(Number));
    expect(range).toEqual([0.5, 1, 0.05, 0.7]);
    await expect(page.locator('output[for="st-scale"]')).toHaveText('0.7×');
  }
  await expect(page.locator('#st-gap')).toHaveValue('-4');
  await expect(page.locator('output[for="st-gap"]')).toHaveText('-4 px');
  const gapRange = await page.locator('#st-gap').evaluate(s => [s.min, s.max, s.step].map(Number));
  expect(gapRange).toEqual([-6, 0, 0.25]);
  // 键盘步进 0.05
  await page.locator('#st-scale').focus();
  await page.keyboard.press('ArrowRight');
  await expect(page.locator('#st-scale')).toHaveValue('0.75');
  await expect(page.locator('output[for="st-scale"]')).toHaveText('0.75×');
  expect(await page.evaluate(() => demo.scale)).toBeCloseTo(0.75, 5);
  await page.keyboard.press('ArrowLeft');
  await expect(page.locator('#st-scale')).toHaveValue('0.7');
  await expect(page.locator('output[for="st-scale"]')).toHaveText('0.7×');
  await closeSettings(page);
});

test('D08 设置自动保存；刷新后重置字体分组只恢复缩放与字距，颜色/行人选项保留', async ({ app: page }) => {
  await openSettings(page);
  await page.locator('#st-scale').focus();
  await page.keyboard.press('ArrowRight');
  await page.keyboard.press('ArrowRight'); // 0.7 → 0.8
  expect(await page.evaluate(() => demo.scale)).toBeCloseTo(0.8, 5);

  await page.locator('#settings [data-page="lyrics"]').click();
  await setRange(page, '#st-gap', -3);
  await expect(page.locator('output[for="st-gap"]')).toHaveText('-3 px');
  await page.locator('[data-color="#ff89bc"]').click();

  await page.locator('#settings [data-page="ped"]').click();
  await page.selectOption('#st-ped', 'bottom');
  await closeSettings(page);

  // 刷新后改动仍在（自动保存）
  await reloadPaused(page);
  const prefs = () => page.evaluate(() => ({ scale: demo.scale, gap: demo.gap, color: demo.color, ped: demo.ped }));
  expect(await prefs()).toEqual({ scale: 0.8, gap: -3, color: '#ff89bc', ped: 'bottom' });

  // 重置字体分组：缩放/字距回默认，颜色与行人选项保留
  await openSettings(page, 'font');
  await page.locator('.st-reset').click();
  expect(await prefs()).toEqual({ scale: 0.7, gap: -4, color: '#ff89bc', ped: 'bottom' });
  await expect(page.locator('#st-scale')).toHaveValue('0.7');
  await expect(page.locator('#st-gap')).toHaveValue('-4');
  await closeSettings(page);

  // 再刷新，重置结果保持且没有连带重置其它分组
  await reloadPaused(page);
  expect(await prefs()).toEqual({ scale: 0.7, gap: -4, color: '#ff89bc', ped: 'bottom' });
});

test('D08 设置窗可拖动，拖动后按 Esc 关闭', async ({ app: page }) => {
  await openSettings(page);
  const win = page.locator('.st-window');
  const before = await win.boundingBox();
  const title = await page.locator('.st-titlebar').boundingBox();
  const sx = title.x + Math.min(140, title.width * 0.3);
  const sy = title.y + title.height / 2;
  await page.mouse.move(sx, sy);
  await page.mouse.down();
  await page.mouse.move(sx + 60, sy + 40, { steps: 5 });
  await page.mouse.up();
  const after = await win.boundingBox();
  expect(Math.abs(after.x - before.x - 60)).toBeLessThan(3);
  expect(Math.abs(after.y - before.y - 40)).toBeLessThan(3);
  await page.keyboard.press('Escape');
  await expect(page.locator('#settings')).toBeHidden();
});

test('设置保存被拒：保留本次生效并提示无法保存，不破坏当前界面', async ({ app: page }) => {
  await openSettings(page, 'lyrics');
  await page.evaluate(() => {
    Storage.prototype.setItem = function () { throw new DOMException('QuotaExceededError', 'QuotaExceededError'); };
  });
  await page.selectOption('#st-sweep-mode', 'off');
  await expect(page.locator('.st-save')).toContainText('仅本次生效，无法保存');
  expect(await page.evaluate(() => demo.sweep)).toBe(false); // 本次界面生效
  expect(await page.evaluate(() => setDemo({ scale: 0.8 }))).toBe(false); // 无法持久化时明确返回 false
  expect(await page.evaluate(() => demo.scale)).toBeCloseTo(0.8, 5);
});
