# Maple Mono CN 字距视觉 Demo

打开 `preview.png` 直接看 2670 × 1370 对比图：并排展示中文 -3、-3.5、-4 px，图底另保留 0 px 原始字距与三档收紧字距的同起点长句。打开 `index.html` 可调整右栏中文间距，默认 -4 px，滑块范围 -6 至 +2 px，设有 0、-3、-3.5、-4、-4.5 px 快捷按钮；左栏始终保留原始 0 px。独立视觉样稿，不连接游戏，不含插件。文字和抽象海岸背景均为本 Demo 自写、自绘。

各档同为 Maple Mono CN Regular；英文始终为 0 px。右侧双语歌词中文 23 px，底部译文中文 27 px。底部使用长句，保持白字黑描边、无底框，按收紧后的实际行宽居中；HTML 增加 23 px 长句自动换行检查。PNG 使用 Pillow 和同一真实 TTF 渲染，不是浏览器截图；HTML 使用该 TTF 生成的 WOFF2，平台抗锯齿会有细微差别。-3 至 -4 px 样例已按实际 PNG 查看字形与可读性；更紧的滑块范围用于探索，并非默认推荐。

字体来自 [subframe7536/maple-font v7.9](https://github.com/subframe7536/maple-font/releases/tag/v7.9) 的 `MapleMono-CN-unhinted.zip`，取其中 `MapleMono-CN-Regular.ttf`。下载的是 CN 版本，不依赖系统中文字体回退；通过 fontTools 的 cmap 核实本 Demo 的 117 个不同汉字全部存在。来源哈希和核验结果见 `font-evidence.json`。

本目录 TTF / WOFF2 均为仅覆盖 Demo 文字的子集，以缩小体积，不能直接用作完整中文字体包。保留原字体名称；上游无 Reserved Font Name 声明。发行包内的完整许可保留在 `assets/LICENSE.txt`，同时附上仓库 `OFL.txt`。重新运行 `render.py` 需要 Pillow、fontTools 与 Brotli，并需将完整上游发行包中的 `MapleMono-CN-Regular.ttf` 提取至仓库 `.tmp/maple-demo/`。脚本只读取该原始字体，不会覆盖输入，再输出 PNG、核验记录与 Demo 子集。
