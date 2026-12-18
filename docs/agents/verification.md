# 综合样稿回归测试实施与执行手册

本次交付是执行文档，仓库尚未配置 npm 测试命令或 CI。可以直接做第一节的手动检查，也可以用第二节的 PowerShell 命令从本文提取一次性脚本。两者都不需要游戏、ViceHook 或原有的临时目录。插件实机验收另见[待验证场景](../design-discussion.md#待验证场景)。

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

## 2. 在 Windows 上运行一次性自动检查

准备 Node.js 和 npm，以及默认位置安装的 Chrome 或 Edge。按需用环境变量 `STUDIO_BROWSER` 指定浏览器可执行文件。首次运行需要从 npm 获取 playwright-core。命令只在仓库的 `.tmp/studio-review` 下写入依赖和临时脚本，浏览器使用独立上下文，不覆盖仓库中的参考截图或日常浏览器设置。

从仓库根目录运行以下 PowerShell。脚本从当前文档提取下方唯一的 JavaScript 代码块。运行前可先审阅代码。已安装指定版本依赖时可跳过安装。

```powershell
$ErrorActionPreference = 'Stop'
$work = '.tmp/studio-review'
New-Item -ItemType Directory -Force -Path $work | Out-Null
$doc = Get-Content -LiteralPath 'docs/agents/verification.md' -Raw -Encoding UTF8
$code = [regex]::Match($doc, '(?ms)^```javascript\r?\n(.*?)^```\r?$')
if (-not $code.Success) { throw '未找到测试代码块' }
Set-Content -LiteralPath "$work/review.cjs" -Value $code.Groups[1].Value -Encoding UTF8
npm.cmd install --prefix $work --no-save --no-audit --no-fund --ignore-scripts playwright-core@1.66.0
if ($LASTEXITCODE -ne 0) { throw '依赖安装失败，请检查 npm 源和网络' }
node "$work/review.cjs"
if ($LASTEXITCODE -ne 0) { throw '回归检查失败，请查看上方第一个错误' }
```

成功时末行显示 `PASS studio`，进程退出码为 0。断言失败、页面异常或缺失资源应产生非零退出码。脚本覆盖关键行为，仍需按第一节目视检查动画、云母和文字质量。

```javascript
const assert = require('node:assert/strict');
const { existsSync } = require('node:fs');
const { pathToFileURL } = require('node:url');
const { chromium } = require('playwright-core');

async function run() {
  const executablePath = [
    process.env.STUDIO_BROWSER,
    'C:/Program Files/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',
    'C:/Program Files/Microsoft/Edge/Application/msedge.exe'
  ].find(p => p && existsSync(p));
  assert(executablePath, '请设置 STUDIO_BROWSER 指向本机浏览器');
  const browser = await chromium.launch({ executablePath });
  const errors = [];
  try {
    const p = await browser.newPage({ viewport: { width: 1440, height: 930 } });
    p.setDefaultTimeout(6000);
    p.on('pageerror', e => errors.push(e.message));
    p.on('requestfailed', req => errors.push(req.url()));
    await p.goto(pathToFileURL('docs/demo/studio/index.html').href);
    await p.click('#play');
    await p.evaluate(() => document.fonts.ready.then(() => true));
    const seek = t => p.evaluate(value => {
      const slider = document.querySelector('#seek');
      slider.value = String(value);
      slider.dispatchEvent(new Event('input'));
    }, t);
    const box = css => p.locator(css).boundingBox();
    const center = b => b.x + b.width / 2;
    await p.click('#gear');
    for (const id of ['general', 'font']) {
      await p.click('[data-page="' + id + '"]');
      assert.deepEqual(await p.locator('#st-scale').evaluate(s =>
        [s.min,s.max,s.step,s.value].map(Number)), [.5,1,.05,.7], 'D01 ' + id);
    }
    await p.locator('#st-scale').press('ArrowRight');
    await p.click('[data-page="lyrics"]');
    await p.selectOption('#st-sweep-mode','original');
    await p.click('[data-page="font"]');
    await p.click('.st-reset');
    assert.deepEqual(await p.evaluate(() =>
      [demo.scale,demo.gap,demo.sweep,demo.originalOnly]), [.7,-4,true,true], 'D08');
    await p.keyboard.press('Escape');
    await seek(9.85);
    await p.click('[data-mode="b"]');
    assert.equal(await p.inputValue('#seek'), '9.85', 'D02');
    const active = '[data-offset="0"] ';
    assert(await p.locator(active + '.zh .sung').isHidden(), 'D03 中文仍在扫词');
    assert(await p.locator(active + '.en .sung').isVisible(), 'D03 原文未扫词');
    for (const [t,who,line] of [[2,'first','海边的风真舒服。'],
        [6,'second','再往前走一小段吧。'],[25,'second','听见了，马上就来。']]) {
      await seek(t);
      const actor = await box('.ped-person.' + who);
      const label = await box('#ped');
      assert.equal(await p.textContent('#ped'),line,'D04 台词 ' + t);
      assert(Math.abs(center(actor)-center(label)) < 22 &&
        label.y+label.height <= actor.y+5, 'D04 头顶位置错误 ' + t);
    }
    await p.evaluate(() => setDemo({radio:'both',police:'both'}));
    await seek(21);
    const ped=await box('#ped'), radio=await box('#radio'), police=await box('#police');
    assert(Math.abs(center(ped)-center(radio))<2 && ped.y+ped.height<radio.y &&
      radio.y+radio.height<police.y, 'D05 回退或字幕避让失败');
    await p.evaluate(() => setDemo({ped:'off'}));
    assert.equal(await box('#ped'),null,'D05 关闭后残留');
    const before=await box('#board');
    await p.evaluate(() => setDemo({mica:true}));
    assert.deepEqual(await box('#board'),before,'D06 切换材质改变布局');
    assert.equal(await p.textContent('.intel-status time'),'2 秒前','D06 计时串位');
    await p.getByText('编辑布局',{exact:true}).click();
    await p.mouse.move(before.x+20,before.y+20);
    await p.mouse.down();
    await p.mouse.move(before.x+90,before.y+60,{steps:5});
    await p.mouse.up();
    assert((await box('#board')).x > before.x+60,'D07 拖动无效');
    await p.getByText('恢复位置',{exact:true}).click();
    assert.deepEqual(await box('#board'),before,'D07 恢复失败');
    await p.evaluate(() => localStorage.setItem('leonida.studio.v1',
      JSON.stringify({scale:1.5,hud:false,mode:'b',gap:-3.5})));
    await p.reload();
    const prefs=()=>p.evaluate(()=>[demo.scale,demo.hud,demo.mode,demo.gap]);
    assert.deepEqual(await prefs(),[.7,false,'b',-3.5],'迁移覆盖了其他偏好');
    await p.evaluate(()=>setDemo({scale:.8}));
    await p.reload();
    assert.deepEqual(await prefs(),[.8,false,'b',-3.5],'刷新后重复迁移');
    assert.deepEqual(errors,[],'浏览器错误或资源缺失');
    console.log('PASS studio');
  } finally { await browser.close(); }
}
run().catch(error => { console.error(error); process.exitCode=1; });
```

## 3. 失败记录与正式化路径

- 记录提交 SHA、系统、浏览器版本、视口、缩放、用例编号、播放时间、期望和实际行为。截图附在记录旁，不覆盖参考图。默认值异常时先区分全新环境与旧配置迁移。
- 浏览器启动失败先检查安装路径。出现选择器超时，核对当前 DOM，扫词使用 `#st-sweep-mode`。旧的 `.tmp/studio-test` 不随 Git 分发，旧脚本使用已移除的控件或错误期望，不能作为通过依据。
- 后续正式化时把上面脚本拆入 `tests/demo/`，按歌词、行人、布局、设置及配置迁移分组，锁定依赖并在 CI 安装匹配的浏览器。迁移完成后本文仅保留正式命令和验收表，避免维护两份脚本。
- 先在独立工作树验证反例。将发言人始终指向第一人时 D04 应失败，把迁移改为重置 HUD 时偏好保留检查应失败。恢复正常代码再全量执行。CI 应以断言和进程退出码判定结果，失败产物单独保存。
- 自动化阶段额外覆盖暂停无漂移、不同视口、字体缺字和加载失败、设置保存被拒及文档链接。墙体遮挡、多人同声与真实音频映射留给离线事件测试和实机验收。
