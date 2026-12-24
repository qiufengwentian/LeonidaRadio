# 采用原生 ASI 与独立字幕渲染

为控制游戏线程开销并独立于 ViceMenu，使用 C++20 和 CMake 构建原生 ASI。首选 DirectWrite、Direct2D、DirectComposition，实际呈现路径需要在 Larp 下验证。默认一个 ASI，确有独立加载或隔离需求时可拆分。

冲突时依次优先保障稳定性、帧时间与性能、字幕准确性与同步、识别覆盖率、视觉特效。

设置窗口采用原生自绘。HUD 布局、文字排版和动画与最终呈现方式分离，便于在 Larp 实测后选择呈现方式。首先验证 DirectComposition 的兼容性与帧耗时，必要时再评估 ViceHook Overlay 等其他原生呈现方式。
