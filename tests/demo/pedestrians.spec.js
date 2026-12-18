'use strict';
const { test, expect } = require('./fixtures');
const { center, seek, setDemo } = require('./helpers');

test('D04 头顶字幕依次跟随第一/第二人，21 秒画外回退中下，25 秒回到第二人', async ({ app: page }) => {
  await setDemo(page, { mode: 'b', ped: 'head', hud: true });
  const cases = [
    { t: 2, who: 'first', line: '海边的风真舒服。', top: true },
    { t: 6, who: 'second', line: '再往前走一小段吧。', top: true },
    { t: 21, who: 'first', line: '这边走，灯还亮着。', top: false },
    { t: 25, who: 'second', line: '听见了，马上就来。', top: true },
  ];
  for (const c of cases) {
    await seek(page, c.t);
    const label = page.locator('#ped');
    await expect(label).toBeVisible();
    await expect(label).toHaveText(c.line);
    // 每次只有一处行人台词，且只有对应的发言人处于说话状态
    await expect(page.locator('#layout #ped')).toHaveCount(1);
    await expect(page.locator('.ped-people text')).toHaveCount(0);
    await expect(page.locator('.ped-person.speaking')).toHaveCount(1);
    await expect(page.locator('.ped-person.' + c.who)).toHaveClass(/\bspeaking\b/);

    const lb = await label.boundingBox();
    if (c.top) {
      await expect(label).not.toHaveClass(/ped-outside|ped-bottom/);
      const actor = await page.locator('.ped-person.' + c.who).boundingBox();
      expect(Math.abs(center(lb) - center(actor))).toBeLessThan(22); // 横向跟随发言人
      expect(lb.y + lb.height).toBeLessThanOrEqual(actor.y + 5); // 位于发言人头像上方
    } else {
      await expect(label).toHaveClass(/\bped-outside\b/);
      const scene = await page.locator('.scene').boundingBox();
      expect(Math.abs(center(lb) - center(scene))).toBeLessThan(2); // 回退到画面中下居中
      expect(lb.y).toBeGreaterThan(scene.y + scene.height * 0.6);
    }
  }
});

test('D05 电台/警频双语时三块字幕居中叠放互不遮挡，关闭行人后无残留', async ({ app: page }) => {
  await setDemo(page, { mode: 'b', hud: true, ped: 'bottom', radio: 'both', police: 'both' });
  await seek(page, 21);
  const ped = await page.locator('#ped').boundingBox();
  const radio = await page.locator('#radio').boundingBox();
  const police = await page.locator('#police').boundingBox();
  expect(Math.abs(center(ped) - center(radio))).toBeLessThan(2);
  expect(ped.y + ped.height).toBeLessThan(radio.y); // 行人在上
  expect(radio.y + radio.height).toBeLessThan(police.y); // 电台在中、警频在下
  await expect(page.locator('#ped')).toHaveText('这边走，灯还亮着。');
  await expect(page.locator('#radio')).toContainText('今晚天晴');
  await expect(page.locator('#radio')).toContainText('Clear skies tonight');
  await expect(page.locator('#police')).toContainText('发现嫌疑人');
  await expect(page.locator('#police')).toContainText('Suspect spotted');

  await setDemo(page, { ped: 'off' });
  await expect(page.locator('#ped')).toBeHidden();
  expect(await page.locator('#ped').boundingBox()).toBeNull();
  const visibleText = await page.evaluate(() => document.body.innerText);
  expect(visibleText).not.toContain('这边走，灯还亮着。'); // 关闭后没有文字残留
  await expect(page.locator('.ped-person.speaking')).toHaveCount(0);
});
