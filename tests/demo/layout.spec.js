'use strict';
const { test, expect } = require('./fixtures');
const { boxOf, expectBoxNear, seek, setDemo } = require('./helpers');

test('D06 云母材质切换只改变材质样式，面板内容/位置与目击计时不变', async ({ app: page }) => {
  await setDemo(page, { mode: 'b', board: true, mica: false, hud: true });
  await seek(page, 21);
  const before = await boxOf(page, '#board');
  const content = await page.locator('#board').innerText();
  const material = () => page.locator('#board .intel-card').evaluate(el => {
    const s = getComputedStyle(el);
    return { backdrop: s.backdropFilter || s.webkitBackdropFilter, background: s.backgroundImage };
  });
  const classic = await material();
  expect(classic.backdrop).toBe('none');

  await setDemo(page, { mica: true });
  await expect(page.locator('.scene')).toHaveClass(/\bmica\b/);
  expectBoxNear(await boxOf(page, '#board'), before, 1.5, 'D06 云母切换位置');
  const frosted = await material();
  expect(frosted.backdrop).toContain('blur'); // 材质可见变化（浏览器支持 backdrop-filter）
  expect(frosted.background).not.toBe(classic.background);
  expect(await page.locator('#board').innerText()).toBe(content);

  for (const t of [2, 10, 21, 30]) {
    await seek(page, t);
    expectBoxNear(await boxOf(page, '#board'), before, 1.5, 'D06 拖进度位置 t=' + t);
    // 播放计时不覆盖目击时间
    await expect(page.locator('.intel-status time')).toHaveText('2 秒前');
    await expect(page.locator('.intel-unit time')).toHaveText('3 秒前');
    expect(await page.locator('#board').innerText()).toBe(content);
  }
});

async function dragGrip(page, label, dx, dy) {
  const grip = page.locator('button.grip', { hasText: label });
  await expect(grip).toBeVisible();
  const b = await grip.boundingBox();
  const sx = b.x + b.width / 2;
  const sy = b.y + b.height / 2;
  await page.mouse.move(sx, sy);
  await page.mouse.down();
  await page.mouse.move(sx + dx, sy + dy, { steps: 5 });
  await page.mouse.up();
}

test('D07 四个模块可拖动且句子不变；完成布局刷新后位置保存；恢复位置回到原位', async ({ app: page }) => {
  await page.locator('[data-mode="b"]').click();
  await seek(page, 9.85);
  const textBefore = await page.locator('.verse[data-offset="0"] .line.zh .base').textContent();
  const initialBoard = await boxOf(page, '#board');
  const initialRadio = await boxOf(page, '#radio');
  const initialPolice = await boxOf(page, '#police');
  const initialLyrics = await page.locator('.lyrics').evaluate(el => el.style.translate);

  await page.getByRole('button', { name: '编辑布局', exact: true }).click();
  await expect(page.locator('button.grip:visible')).toHaveCount(4);
  for (const name of ['战术板', '歌词', '汽车电台', '警频']) {
    await expect(page.locator('button.grip', { hasText: name })).toBeVisible();
  }

  const targets = {
    '战术板': page.locator('#board'),
    '歌词': page.locator('.lyrics'),
    '汽车电台': page.locator('#radio'),
    '警频': page.locator('#police'),
  };
  for (const [name, dx, dy] of [['战术板', 90, 60], ['歌词', -70, -20], ['汽车电台', -50, -30], ['警频', 60, -30]]) {
    const target = targets[name];
    const before = await target.evaluate(el => el.style.translate);
    await dragGrip(page, name, dx, dy);
    const after = await target.evaluate(el => el.style.translate);
    expect(after, name + ' 应发生位移').not.toBe(before);
    expect(after).not.toBe('');
  }
  // 拖动不改变句子与播放时间
  await expect(page.locator('.verse[data-offset="0"] .line.zh .base')).toHaveText(textBefore);
  await expect(page.locator('#seek')).toHaveValue('9.85');

  const movedBoard = await boxOf(page, '#board');
  expect(movedBoard.x).toBeGreaterThan(initialBoard.x + 60);
  const movedLyrics = await page.locator('.lyrics').evaluate(el => el.style.translate);
  await page.getByRole('button', { name: '完成布局', exact: true }).click();
  await expect(page.locator('button.grip:visible')).toHaveCount(0);

  // 刷新后位置保存
  await page.reload();
  await page.evaluate(() => document.fonts.ready.then(() => true));
  await page.locator('#play').click();
  expectBoxNear(await boxOf(page, '#board'), movedBoard, 1.5, 'D07 刷新后战术板位置');
  expect(await page.locator('.lyrics').evaluate(el => el.style.translate)).toBe(movedLyrics);

  // 恢复位置回到初始
  await page.getByRole('button', { name: '编辑布局', exact: true }).click();
  await page.getByRole('button', { name: '恢复位置', exact: true }).click();
  expectBoxNear(await boxOf(page, '#board'), initialBoard, 1.5, 'D07 恢复后战术板位置');
  expectBoxNear(await boxOf(page, '#radio'), initialRadio, 1.5, 'D07 恢复后电台位置');
  expectBoxNear(await boxOf(page, '#police'), initialPolice, 1.5, 'D07 恢复后警频位置');
  expect(await page.locator('.lyrics').evaluate(el => el.style.translate)).toBe(initialLyrics);
});
