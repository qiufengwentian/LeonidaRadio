'use strict';
const base = require('@playwright/test');
const { DEMO_URL, waitForFonts } = require('./helpers');

// app 夹具：打开样稿、等待字体、暂停在 0 秒，并收集整个用例期间的页面错误与资源加载失败。
const test = base.test.extend({
  app: async ({ page }, use) => {
    const errors = [];
    page.on('pageerror', e => errors.push('pageerror: ' + e.message));
    page.on('requestfailed', r => errors.push('requestfailed: ' + r.url()));
    await page.goto(DEMO_URL);
    await waitForFonts(page);
    await page.locator('#play').click(); // 默认在播放；点击后暂停，由用例用 seek 定住时间
    await use(page);
    base.expect(errors, '页面存在未捕获异常或资源加载失败').toEqual([]);
  },
});

module.exports = { test, expect: base.expect, rawTest: base.test };
