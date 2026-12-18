# 综合样稿回归测试实施与执行手册

综合样稿的自动回归测试位于 `tests/demo/`，使用 `@playwright/test`，版本由 `package.json` 与 `package-lock.json` 锁定。样稿本身不需要构建，可以直接打开；不需要游戏、ViceHook 或原有的临时目录。CI 工作流在 `.github/workflows/demo-tests.yml`，运行与本地相同的命令。手动验收的目视项与自动脚本使用同一提交、同一组用例编号。

## 1. 手动验收

从仓库根目录打开 [综合样稿](../demo/studio/index.html)。建议使用单独的浏览器配置，禁用会拦截快捷键的扩展。先用 100% 页面缩放，记录视口大小。需要精确定位时先按底栏暂停，再拖动进度条。默认不开启「减少动态效果」时可观察过渡。

| 编号 | 操作 | 合格条件 |
| --- | --- | --- |
| D01 | 新配置打开页面，在常规及字体页查看缩放 | 两处均为 0.7×，范围 0.5×～1.0×，步长 0.05。中文字距基准 -4 px |
| D02 | 暂停在 9.85 秒，切换 A/B，交换双语，再改成单语 | 时间不跳，中文默认在上。两行右缘一致，切换单语后另一行隐藏 |
| D03 | 依次选择双语扫词、仅原文、关闭，再更换高亮颜色 | 只有对应文字的已唱部分变色，无重影。关闭后仍可逐句换行 |
| D04 | 头顶模式依次查看 2 秒、6 秒、21 秒、25 秒 | 分别跟随左侧第一人、第二人、回退中下、回到第二人。每次只有一处行人台词 |
| D05 | 汽车电台与警频均设双语，行人设中下再关闭 | 三块字幕互不遮挡。关闭后没有行人文字残留 |
| D06 | 切换云母并反复拖动进度 | 面板内容和位置不变，材质可见变化。播放计时不覆盖目击时间。浏览器不支持虚化时单记环境限制 |
| D07 | 拖动战术板，结束编辑，刷新后再恢复位置 | 位置保存且恢复原位。四个模块都可拖动，字幕句子不会因此改变 |
| D08 | 打开设置，改变缩放、颜色和行人模式。刷新后重置字体分组 | 字距和缩放回到默认，颜色、行人选项保留。设置窗可拖动，Esc 关闭 |
| D09 | 分别检查 1920×1080、2560×1440 和较窄窗口 | 观察文字裁切、设置窗滚动、字幕与歌词碰撞。记录实际视口和舞台尺寸，浏览器内的 16:9 舞台无法证明原生超宽屏兼容 |

## 2. 自动回归

准备 Node.js 与 npm（CI 使用 Node 22）。在仓库根目录执行：

```powershell
npm ci
npx playwright install chromium   # 首次或浏览器版本变化时执行；等价于 npm run test:demo:install
npm run test:demo
```

- 依赖由 `package-lock.json` 锁定；`npx playwright install chromium` 安装与锁定版本匹配的 Chromium。已有本机 Chrome 时可设置 `DEMO_CHANNEL=chrome`（PowerShell：`$env:DEMO_CHANNEL='chrome'`）改用系统 Chrome 通道。
- 只跑一组：`npx playwright test tests/demo/lyrics.spec.js`（或下表中的其它文件）。
- 通过时退出码为 0，末行显示 `N passed`。断言失败、页面未捕获异常或资源加载失败都会产生非零退出码。不设置重试来掩盖偶发失败。
- 默认视口 1440×930、无头 Chromium、独立浏览器上下文；只写入被忽略的 `test-results/`（失败截图、trace、error-context）与 `playwright-report/`（HTML 报告），不覆盖 `docs/demo/studio/*.png` 参考图或日常浏览器配置。

| 文件 | 覆盖 |
| --- | --- |
| `tests/demo/lyrics.spec.js` | D02、D03；F-01 纯白高亮回归（非自动配色压暗未唱层、自动配色与例外路径不变）；暂停无漂移 |
| `tests/demo/pedestrians.spec.js` | D04 行人头顶跟随与画外回退；D05 三块字幕避让与关闭无残留 |
| `tests/demo/layout.spec.js` | D06 云母材质与目击计时；D07 四模块拖动、保存、刷新恢复与复位 |
| `tests/demo/settings.spec.js` | D01 缩放/字距范围与默认值；D08 自动保存、分组重置、设置窗拖动与 Esc；保存被拒提示 |
| `tests/demo/config-migration.spec.js` | 旧版配置迁移保留无关偏好、刷新不重复迁移、v2 越界与非法值归一化 |
| `tests/demo/resilience.spec.js` | Maple 子集缺字覆盖（歌词/歌曲信息/各类字幕）；字体加载失败时回退等宽且页面仍可交互 |
| `tests/demo/responsive.spec.js` | 1920×1080、2560×1440、1100×720 下舞台保持 16:9 且不溢出、中下三块字幕不碰撞、设置窗可滚动触达重置按钮 |
| `tests/demo/docs-links.spec.js` | 仓库 Markdown 的本地链接、图片与标题锚点均可解析 |

自动检查覆盖关键行为、几何与样式断言；动画观感、云母材质观感、文字质量与设置窗视觉仍需按第一节目视检查。浏览器内的 16:9 舞台不能证明原生超宽屏（21:9/32:9）或 4K 兼容。

## 3. 失败记录、反例验证与边界

- **失败记录**：记录提交 SHA、操作系统、浏览器版本、视口、页面缩放、用例编号、播放时间、期望与实际行为。失败截图、trace 与 error-context 由测试写入 `test-results/`，不要覆盖参考图。默认值异常时先区分全新环境与旧配置迁移。
- **CI**：`.github/workflows/demo-tests.yml` 在推送到 `main`、Pull Request 与手动触发时执行 `npm ci` → `npx playwright install --with-deps chromium` → `npm run test:demo`，以断言与进程退出码判定；失败时把 `test-results/` 与 `playwright-report/` 作为独立 artifact 上传（保留 7 天）。本仓库是 SHA-256 对象格式，检出使用 `actions/checkout@v7.0.1`（旧版 v4 先以 SHA-1 初始化，会报 `couldn't find remote ref <sha>`）。
- **反例验证**：在独立 Git 工作树中注入反例，确认对应用例因此失败，再还原并全量通过。正式化时已验证：
  1. 把 `docs/demo/studio/ped.js` 的发言人恒改为第一人 → `pedestrians.spec.js` 的 D04 用例失败；
  2. 把 `docs/demo/studio/config.js` 的旧版本迁移改为同时重置 `hud` → `config-migration.spec.js` 的旧配置迁移用例失败。
  以后修改用例或样稿实现时，应在独立工作树重复这一流程，避免测试只是照抄实现。
- **已自动覆盖的边界**：暂停无漂移、三种浏览器视口、字体缺字覆盖与加载失败回退、设置保存被拒、文档链接与锚点。
- **仍留给后续验证**：墙体遮挡、多人同声与真实音频映射留给离线事件测试和实机验收；游戏内原生绘制、输入隔离与性能不在浏览器样稿结论内。样稿通过不等于游戏行为通过。
