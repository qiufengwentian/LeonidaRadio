# #50 测试包构建入口

本目录为独立的离线安装与打包入口。它只将真实 Release 产物 `LeonidaRadio.asi`、现有 Maple 字体及真实界面词条组装成可重复的 ZIP，不修改业务模块。

## 注册打包入口

`packaging/CMakeLists.txt` 不编译 C++，使用打包前的真实 `LeonidaRadio` 生产目标产物。以下示例从仓库根目录的 PowerShell 启动；每条配置和构建命令各自通过一次 `cmd.exe` 调用加载开发环境，先构建已合入 #2 的干净 Release 目录，再调用打包入口。示例路径按本机工具链和当前仓库位置填写，构建目录均留在忽略的 `.tmp/`。

```powershell
cmd.exe /d /s /c 'call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul && "C:\Program Files\CMake\bin\cmake.exe" -S . -B .tmp/package-clean -G Ninja "-DCMAKE_MAKE_PROGRAM=C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF "-DLEONIDARADIO_VICEHOOK_SDK=F:/Porject/LeonidaRadio/.tmp/vicehook/SDK" "-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Brepro" "-DCMAKE_SHARED_LINKER_FLAGS_RELEASE=/Brepro"'
if ($LASTEXITCODE -ne 0) { throw 'clean Release configure failed' }
cmd.exe /d /s /c 'call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul && "C:\Program Files\CMake\bin\cmake.exe" --build .tmp/package-clean --target LeonidaRadio'
if ($LASTEXITCODE -ne 0) { throw 'clean Release build failed' }
$repo = (Get-Location).Path.Replace('\','/')
& 'C:\Program Files\CMake\bin\cmake.exe' -S packaging -B .tmp/package-cmake "-DLEONIDARADIO_PRODUCTION_ASI=$repo/.tmp/package-clean/LeonidaRadio.asi"
if ($LASTEXITCODE -ne 0) { throw 'package configure failed' }
& 'C:\Program Files\CMake\bin\cmake.exe' --build .tmp/package-cmake --target package
if ($LASTEXITCODE -ne 0) { throw 'package failed' }
```

`LEONIDARADIO_PRODUCTION_ASI` 必填并指向真实生产目标 `LeonidaRadio` 的 Release 输出；建议像示例一样传绝对路径再由打包清单核对名称与格式，因为 CMake 命令行会先把相对路径按调用时工作目录规范化。不得把 `fake_vicehook.dll` 或测试夹具当生产产物。`package` 开始时会清理自己的 `dist/` 和临时 stage，避免失败后留下上次归档；随后从 `Runtime` 安装组件重新生成 stage 并写 ZIP。`cmake --install <打包构建目录> --prefix <安装目录>` 只安装白名单文件，不会顺带写出 ZIP。最终 `package` 目标只归档 `Runtime` 安装组件，安装时白名单外文件不会进入 ZIP。

安装阶段只复制白名单文件。Python 归档器验证 ASI 为 AMD64 PE DLL、与传入源字节一致，并逐项比对现有字体、许可证、说明和界面语言资源；多余文件、空文件、损坏资源与失败校验会拒绝打包。ZIP 先写同目录临时文件再原子替换，失败不留下未完成包。

## 自动回归

- `node --test tests/packaging.test.cjs`：检查三种界面语言的 86 个相同键、真实翻译内容、字体和许可原字节、安装说明、清单及打包工具版本；没有集成输入时明确不执行正式验收。
- `$env:LEONIDARADIO_PREBUILT_ASI='<已由真实 Release 根构建产出的 LeonidaRadio.asi 路径>'; node --test tests/packaging.test.cjs`：可选的独立安装契约。它用该真实预构建 ASI 配置白名单安装入口，验证普通 `cmake --install` 只产生 ASI 与同名目录、`package` 才写 `dist/`，解压后核对内容，并确认错误或非 DLL 输入会被拒绝。未提供变量时这一项明确跳过，不借用其它工作树的构建产物，不生成正式测试包。
- `$env:LEONIDARADIO_PACKAGE_ACCEPTANCE='1'; node --test tests/packaging.test.cjs`：正式验收。没有含 #2 的集成根 `CMakeLists.txt` 会明确失败。脚本从外部工作目录使用相对路径调用真实生产根 CMake，连续两次分别配置、编译并打包两个干净目录。它比较 ZIP SHA-256、解压后完整文件清单和逐文件哈希，确认根只有一个 ASI 且哈希等于本次真实生产目标，在两个独立空目录解压，并从包内以相对路径只读检查安装资源。
- 自动回归不运行游戏、不写游戏目录、不改安全软件、不外发消息或更新跟踪器；包结构通过不能替代实机结论。

## 内容与可重复性

- `packaging/manifest.json` 是版本、文件名、资源映射、空目录与许可集合的单一来源。`docs/installation.md` 原样安装为 `LeonidaRadio/README.md`。
- `packaging/locales/{zh-CN,zh-TW,en}.json` 从 `demos/hud/settings.js` 的真实设置词典导出，保留 86 项相同键与非空实际文本。原生设置窗口的国际化运行时由其它票负责；本票发布可用资源，不宣称完成原生接线。
- `demos/hud/Maple.ttf`、`demos/hud/LICENSE.txt` 原字节复用，另附项目 `LICENSE` 全文。第三方依赖核对使用 Context7 查看 CMake 与 Python 官方文档，以及 GitHub MCP 的公开仓库读取；构建采用固定 MSVC、CMake 4.5、Python 3.14.6、zlib 1.3.2。没有新增第三方包或下载依赖。
- `packaging/make_package.py` 固定 Python 3.14.6、zlib 1.3.2、deflate 9 级、ZIP 时间 1980-01-01 00:00:00、条目顺序、POSIX 权限、文件名编码与版本；不读取当前时间或本地时区。生产编译固定 `/Brepro` 才能保证清理构建的 ASI 字节稳定，根 CMake 接入在放行后应同时应用它。ZIP 字节可重复范围是这一锁定的工具链。

## 人工待测

**需人工辅助测试 · M8 · 待实测**：在预装 ViceHook 的干净 Larp 模组目录解压测试包，记录 ZIP 和 ASI 的 SHA-256、游戏/ViceHook/插件版本、启动退出日志及资源与显示结果。没有实机证据时保留待测，不把 P9 自动检查记作实测通过。
