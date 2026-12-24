import assert from 'node:assert/strict';
import { mkdir, readFile, readdir, access } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { chromium } from 'playwright-core';

const demo = new URL('../demos/hud/index.html', import.meta.url).href;
const output = '.tmp/hud-check';
const errors = [];

async function checkLinks(root) {
  for (const entry of await readdir(root, { withFileTypes: true })) {
    const file = resolve(root, entry.name);
    if (entry.isDirectory()) {
      if (entry.name === 'docs' || root !== '.') await checkLinks(file);
      continue;
    }
    if (!file.endsWith('.md')) continue;
    const contents = await readFile(file, 'utf8');
    for (const [, target] of contents.matchAll(/\]\(([^)#\s]+)(?:#[^)]*)?\)/g)) {
      if (!/^\w+:/.test(target)) await access(resolve(dirname(file), decodeURIComponent(target)));
    }
  }
}

async function openDemo(browser, locale) {
  const page = await browser.newPage({ locale, viewport: { width: 1920, height: 1080 } });
  page.setDefaultTimeout(5000);
  page.on('pageerror', error => errors.push(error.message));
  page.on('requestfailed', request => errors.push(request.url()));
  // Freeze playback before the first frame. Advance only for explicit sweep checks.
  await page.clock.install({ time: new Date('2026-01-01T00:00:00Z') });
  await page.clock.pauseAt(new Date('2026-01-01T00:00:10Z'));
  await page.goto(demo);
  await page.evaluate(() => document.fonts.ready);
  return page;
}

async function checkLanguages(browser) {
  for (const [locale, language] of [
    ['zh-SG', 'zh-CN'], ['zh-TW', 'zh-TW'], ['zh-HK', 'zh-TW'],
    ['zh-Hant-CN', 'zh-TW'], ['en-US', 'en'], ['fr-FR', 'en'],
  ]) {
    const page = await openDemo(browser, locale);
    assert.equal(await page.locator('html').getAttribute('lang'), language, locale);
    assert.equal(await page.evaluate(() => window.demo.lyrics), language === 'en' ? 'original' : 'both');
    assert.equal(await page.locator('.active p').count(), language === 'en' ? 1 : 2);
    await page.close();
  }
}

async function snapshot(page, name) {
  await page.screenshot({ path: output + '/' + name + '.jpg', quality: 92, animations: 'disabled' });
}

async function checkHud(page) {
  const panel = page.locator('#lr-settings');
  const shortcut = () => page.keyboard.press('Control+Alt+0');
  const tab = name => panel.locator('[data-page="' + name + '"]').click();
  const select = (key, value) => panel.locator('#lr-' + key).selectOption(value);
  const active = page.locator('.lyric-row.active p');
  const background = selector => page.locator(selector).evaluate(el => getComputedStyle(el).backgroundColor);
  assert.ok(await page.evaluate(() => [...document.fonts].some(font => font.family === 'Maple' && font.status === 'loaded')));
  assert.equal(await panel.isVisible(), false);
  assert.equal(await page.locator('#dispatch.mica').count(), 0);
  assert.equal(await page.locator('#songProgressRow').isVisible(), false);
  assert.equal(await page.locator('#pedCaption').getAttribute('data-background'), 'none');
  assert.equal(await background('#lyrics'), 'rgba(0, 0, 0, 0)');
  assert.equal(await active.first().evaluate(el => getComputedStyle(el).textAlign), 'right');
  assert.match(await active.first().innerText(), /\p{Script=Han}/u);
  assert.match(await active.last().innerText(), /[a-z]/i);
  assert.equal(await page.locator('#radioLines p').count(), 1);

  for (const width of [3840, 2560, 1920]) {
    const height = width * 9 / 16;
    await page.setViewportSize({ width, height });
    await shortcut();
    await select('res', String(width));
    await shortcut();
    assert.ok(await panel.isHidden());
    for (const id of ['stage', 'dispatch', 'lyrics', 'pedCaption', 'bottomCaptions']) {
      const box = await page.locator('#' + id).boundingBox();
      assert.ok(box && box.x >= 0 && box.y >= 0 && box.x + box.width <= width + 1 &&
        box.y + box.height <= height + 1, id + ' ' + width);
      if (id === 'stage') assert.equal(box.width, width);
    }
    await snapshot(page, 'hud-' + height);
  }

  await shortcut();
  const slider = panel.locator('#lr-spacing');
  assert.equal(await slider.inputValue(), '-40');
  await snapshot(page, 'settings');
  const widths = async () => page.evaluate(() =>
    ['.lr-preview-zh', '#radioLines', '.lyric-row.active'].map(selector =>
      [...document.querySelectorAll(selector + ' .han')].reduce((sum, el) => sum + parseFloat(el.style.width), 0)));
  const initial = await widths();
  await slider.press('Home');
  assert.equal(await slider.inputValue(), '-50');
  const tight = await widths();
  await slider.press('End');
  assert.equal(await slider.inputValue(), '0');
  const normal = await widths();
  initial.forEach((value, i) => assert.ok(tight[i] < value && value < normal[i], 'spacing ' + i));
  await tab('captions');
  assert.equal((await widths())[0], normal[0], 'captions preview spacing');
  await select('lyrics', 'original');
  assert.ok(await panel.locator('.lr-preview-zh').isHidden());
  assert.equal(await active.count(), 1);
  await select('lyrics', 'both');
  await select('bottom', 'both');
  await select('order', 'original');
  for (const selector of ['.lr-preview-lines', '#radioLines', '.lyric-row.active']) {
    assert.match(await page.locator(selector + ' > :first-child').innerText(), /^[A-Za-z]/);
  }
  await page.evaluate(() => window.setDemoPedAnchor({ visible: false }));
  assert.ok(await page.locator('#pedFallback').isVisible());
  assert.equal(await background('#pedFallback'), 'rgba(0, 0, 0, 0)');
  await tab('lyricSettings');
  const fill = () => active.first().locator('.lyric-token').evaluateAll(tokens =>
    tokens.reduce((total, el) => total + parseFloat(el.style.getPropertyValue('--token-fill') || '0%'), 0));
  for (const theme of ['sunset', 'tide', 'neon', 'mono']) {
    await panel.locator('button[data-theme="' + theme + '"]').click();
    assert.equal(await page.locator('#lyrics').getAttribute('data-theme'), theme);
    const before = await fill();
    await page.clock.runFor(160);
    const after = await fill();
    assert.ok(after > before, theme + ' ' + before + ' -> ' + after);
  }
  await panel.locator('#lr-showProgress').click();
  assert.ok(await page.locator('#songTime').isVisible());
  await panel.locator('#lr-showTime').click();
  assert.ok(await page.locator('#songTime').isHidden());
  await panel.locator('#lr-progressWidth').press('Home');
  assert.equal(await page.locator('#songProgressRow').evaluate(el => el.style.width), '45%');
  await tab('appearance');
  await select('lang', 'zh-TW');
  await panel.locator('[data-action="save"]').click();
  await page.reload();
  await shortcut();
  assert.equal(await panel.locator('#lr-lang').inputValue(), 'zh-TW');
  assert.equal(await slider.inputValue(), '0');
  await select('lang', 'en');
  assert.equal(await page.evaluate(() => window.demo.lyrics), 'both', 'manual lyrics mode');
  await panel.locator('[data-action="reset"]').click();
  assert.equal(await panel.locator('#lr-lang').inputValue(), 'zh-CN');
  assert.equal(await slider.inputValue(), '-40');
  await page.keyboard.press('Escape');
  assert.ok(await panel.isHidden());
}

await checkLinks('.');
await mkdir(output, { recursive: true });
const browser = await chromium.launch({ channel: 'chrome' });
try {
  await checkLanguages(browser);
  await checkHud(await openDemo(browser, 'zh-CN'));
  assert.deepEqual(errors, []);
  console.log('HUD checks passed. Screenshots: ' + output);
} finally {
  await browser.close();
}
