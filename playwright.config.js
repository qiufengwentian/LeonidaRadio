// Leonida Radio 综合样稿自动回归测试（正式套件）。
// 依赖版本由 package-lock.json 锁定；浏览器由 `npx playwright install chromium` 安装。
const { defineConfig } = require('@playwright/test');

const channel = process.env.DEMO_CHANNEL || undefined;

module.exports = defineConfig({
  testDir: './tests/demo',
  outputDir: 'test-results',
  fullyParallel: true,
  forbidOnly: !!process.env.CI,
  // 不用重试掩盖偶发失败：每次运行都必须稳定通过。
  retries: 0,
  workers: process.env.CI ? 2 : undefined,
  reporter: [['list'], ['html', { open: 'never', outputFolder: 'playwright-report' }]],
  expect: { timeout: 5000 },
  use: {
    browserName: 'chromium',
    ...(channel ? { channel } : {}),
    headless: true,
    viewport: { width: 1440, height: 930 },
    screenshot: 'only-on-failure',
    trace: 'retain-on-failure',
  },
});
