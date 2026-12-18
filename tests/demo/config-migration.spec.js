'use strict';
const { test, expect } = require('./fixtures');
const { reloadPaused, setDemo } = require('./helpers');

test('旧配置迁移：移除超范围旧缩放，保留 hud/mode/gap；保存新缩放后刷新不再重复迁移', async ({ app: page }) => {
  await page.evaluate(() => localStorage.setItem('leonida.studio.v1', JSON.stringify({ scale: 1.5, hud: false, mode: 'b', gap: -3.5 })));
  await reloadPaused(page);
  const prefs = () => page.evaluate(() => ({ scale: demo.scale, hud: demo.hud, mode: demo.mode, gap: demo.gap }));
  expect(await prefs()).toEqual({ scale: 0.7, hud: false, mode: 'b', gap: -3.5 });
  expect(await page.evaluate(() => JSON.parse(localStorage.getItem('leonida.studio.v1')).version)).toBe(2);

  await setDemo(page, { scale: 0.8 });
  await reloadPaused(page);
  expect(await prefs()).toEqual({ scale: 0.8, hud: false, mode: 'b', gap: -3.5 }); // 不重复迁移覆盖新偏好
});

test('v2 配置归一化：越界缩放/字距钳制到有效范围，非法枚举回落默认', async ({ app: page }) => {
  await page.evaluate(() => localStorage.setItem('leonida.studio.v1', JSON.stringify({
    version: 2, scale: 1.5, gap: -99, mode: 'zzz', color: 'red', ped: 'head', language: 'xx',
  })));
  await reloadPaused(page);
  const state = await page.evaluate(() => ({ scale: demo.scale, gap: demo.gap, mode: demo.mode, color: demo.color, language: demo.language }));
  expect(state).toEqual({ scale: 1, gap: -6, mode: 'a', color: 'auto', language: 'both' });
});
