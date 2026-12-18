'use strict';
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { expect } = require('@playwright/test');

const DEMO_PATH = path.resolve(__dirname, '../../docs/demo/studio/index.html');
const DEMO_URL = pathToFileURL(DEMO_PATH).href;
const ACTIVE = '.verse[data-offset="0"] ';

async function waitForFonts(page) {
  await page.evaluate(() => document.fonts.ready.then(() => true));
}

/** 通过进度条 input 事件把模拟时间定在 t 秒（播放需已暂停）。 */
async function seek(page, t) {
  await page.evaluate(value => {
    const slider = document.querySelector('#seek');
    slider.value = String(value);
    slider.dispatchEvent(new Event('input', { bubbles: true }));
  }, t);
}

/** 与样稿公开的 window.setDemo(patch) 相同入口；返回能否持久化。 */
async function setDemo(page, patch) {
  return page.evaluate(p => window.setDemo(p), patch);
}

async function openSettings(page, tab) {
  await page.locator('#gear').click();
  await expect(page.locator('#settings')).toBeVisible();
  if (tab) await page.locator(`#settings [data-page="${tab}"]`).click();
}

async function closeSettings(page) {
  await page.keyboard.press('Escape');
  await expect(page.locator('#settings')).toBeHidden();
}

/** 刷新页面并重新暂停（刷新后样稿默认处于播放状态）。 */
async function reloadPaused(page) {
  await page.reload();
  await waitForFonts(page);
  await page.locator('#play').click();
}

/** 设置滑块：写入值并派发 input 事件，等价于用户拖动。 */
async function setRange(page, selector, value) {
  await page.locator(selector).evaluate((el, v) => {
    el.value = String(v);
    el.dispatchEvent(new Event('input', { bubbles: true }));
  }, value);
}

async function boxOf(page, selector) {
  const box = await page.locator(selector).first().boundingBox();
  expect(box, `元素 ${selector} 不可见`).not.toBeNull();
  return box;
}

const center = b => b.x + b.width / 2;
const right = b => b.x + b.width;
const bottom = b => b.y + b.height;

function expectBoxNear(actual, expected, tolerance = 1.5, message = '') {
  for (const key of ['x', 'y', 'width', 'height']) {
    expect(
      Math.abs(actual[key] - expected[key]),
      `${message} ${key}: ${actual[key]} 与期望 ${expected[key]} 偏差超过 ${tolerance}px`
    ).toBeLessThanOrEqual(tolerance);
  }
}

/** 把 `clip-path: inset(0px 39.9% 0px 0px)` 的右侧裁剪百分比转成数字。 */
function parseClipRight(clip) {
  const m = /inset\(0(?:px)?\s+([\d.]+)%/.exec(clip);
  return m ? Number(m[1]) : NaN;
}

module.exports = {
  ACTIVE, DEMO_PATH, DEMO_URL, bottom, boxOf, center, closeSettings, expectBoxNear,
  openSettings, parseClipRight, reloadPaused, right, seek, setDemo, setRange, waitForFonts,
};
