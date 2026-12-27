# #50 测试包构建入口

本目录为独立的安装与打包入口。它只将真实 Release 产物 `LeonidaRadio.asi`、现有 Maple 字体、许可和正式界面词典组装成可重复的 ZIP，不修改业务模块。

## 注册打包入口

`packaging/CMakeLists.txt` 不编译 C++，使用打包前的真实 `LeonidaRadio` 生产目标产物。以下示例从仓库根目录的 PowerShell 启动。工具路径应从当前主机工具链取得，不在脚本中写死；构建目录均留在忽略的 `.tmp/`。

```powershell
$cmake = (Get-Command cmake -ErrorAction Stop).Source
$sdk = '<ViceHook SDK 目录；包含 inc/main.h 与 lib/ViceHook.lib>'
$generator = '<本机 MSVC 生成器名称，例如 Ninja>'
# 如未预先加载 x64 MSVC，先在同一会话调用本机开发者环境脚本。
& $cmake -S . -B .tmp/package-clean -G $generator -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF "-DLEONIDARADIO_VICEHOOK_SDK=$sdk" "-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Brepro" "-DCMAKE_SHARED_LINKER_FLAGS_RELEASE=/INCREMENTAL:NO /Brepro"
if ($LASTEXITCODE -ne 0) { throw 'clean Release configure failed' }
& $cmake --build .tmp/package-clean --config Release --target LeonidaRadio
if ($LASTEXITCODE -ne 0) { throw 'clean Release build failed' }
$repo = (Get-Location).Path.Replace('\','/')
$asi = "$repo/.tmp/package-clean/Release/LeonidaRadio.asi"
if (-not (Test-Path -LiteralPath $asi)) { $asi = "$repo/.tmp/package-clean/LeonidaRadio.asi" }
& $cmake -S packaging -B .tmp/package-cmake "-DLEONIDARADIO_PRODUCTION_ASI=$asi"
if ($LASTEXITCODE -ne 0) { throw 'package configure failed' }
& $cmake --build .tmp/package-cmake --target package
if ($LASTEXITCODE -ne 0) { throw 'package failed' }
```

`LEONIDARADIO_PRODUCTION_ASI` 必填并指向真实生产目标 `LeonidaRadio` 的 Release 输出；清单核对其名称为 `LeonidaRadio.asi`，归档器核对 AMD64 PE DLL 格式和字节。不得把 `fake_vicehook.dll`、测试宿主或测试夹具当生产产物。`package` 开始时会清理自己的 `dist/` 和临时 stage，避免失败后留下上次归档。随后从 `Runtime` 安装组件重新生成 stage 并写 ZIP。`cmake --install <打包构建目录> --prefix <安装目录>` 只安装清单列出的文件与空目录，不会顺带写出 ZIP。最终 `package` 目标只归档 `Runtime` 安装组件，清单外文件不会进入 ZIP。

集成后的根工程也注册 `package` 目标，它只接受 `Release` 配置并从当前根构建树取得真实 `LeonidaRadio.asi`，再转调本目录。多配置生成器须显式调用 `& $cmake --build .tmp/package-clean --config Release --target package`；省略 `--config` 或传入 `Debug` 等其它配置会在打包前失败并给出正确调用方式，不生成 ZIP。单配置构建树须先单独配置为 `Release`，再调用 `--build <release-build-directory> --target package`。常规 Debug ASI 开发构建可继续使用，不作为测试包输入。

清单是安装白名单、空目录、源资源、依赖和归档文件名的单一来源。CMake 读取 `schema_version: 2` 的 `packaging/manifest.json`：`files` 映射安装相对路径到仓库源，`directories` 列空目录，`licenses` 通过 `asset` 引用同一 `files` 表，归档器逐项验证实际 stage 与清单及源字节一致。更改安装资源只需更新清单和对应源文件；缺源、多余文件、空文件、损坏 JSON 或失败校验会拒绝打包。ZIP 先写同目录临时文件再原子替换，失败清理临时文件。

## 自动回归

工具链通过显式配置或探测取得：`LEONIDARADIO_PACKAGE_CMAKE`（或 `CMAKE_COMMAND`）指定 CMake 3.24+，`LEONIDARADIO_PACKAGE_PYTHON` 指定 Python，归档器另外校验清单锁定的 Python 3.14.6 与 zlib 1.3.2。CTest 注册会自动转发 CMake、Python 以及下表中的正式验收变量，不依赖固定盘符或 IDE 版本目录。独立安装契约和清单回归需要显式传入一个真实预构建 ASI：

```powershell
$env:LEONIDARADIO_PREBUILT_ASI = '<已由真实 Release 根构建产出的 LeonidaRadio.asi 路径>'
$env:LEONIDARADIO_PACKAGE_CMAKE = '<本机 CMake 3.24+ 可执行文件>'
$env:LEONIDARADIO_PACKAGE_PYTHON = '<Python 3.14.6 可执行文件>'
node --test tests/packaging.test.cjs
```

- `node --test tests/packaging.test.cjs`：检查正式界面词典的 89 个相同键、必要 UI 词条与原字节摘要、字体和许可原字节、安装说明、清单来源及打包工具版本；没有 `LEONIDARADIO_PREBUILT_ASI` 时相关安装回归明确跳过，不借用其它工作树产物。归档清单回归用独立构造的实际 ZIP 验证不同层级同名文件、目录完整相对路径与错层级拒绝，该夹具只测试清单逻辑。坏 ASI 回归允许配置期或打包期拒绝，只断言非零退出、有效诊断以及无 ZIP 或残片。
- 可选独立安装契约与清单变体：用显式真实预构建 ASI 验证普通 `cmake --install` 仅写出清单布局与同名空目录、`package` 才写 `dist/`、解压后逐文件路径和原字节一致。清单变体复制打包入口到 `.tmp/`，改动 manifest 加入真实内容副本和嵌套空目录，确认安装、归档和构建依赖均由清单驱动。该预构建输入只验证安装打包逻辑，不生成正式测试包。
- `$env:LEONIDARADIO_PACKAGE_ACCEPTANCE='1'`：正式验收入口，同时明确提供下列输入。没有放行 #2 的集成根 `CMakeLists.txt` 时会明确失败；取得最终主干后，脚本从外部工作目录以相对路径调用真实根 CMake，连续两次分别配置、编译并打包两个干净目录，比较 ZIP SHA-256、完整文件清单和逐文件哈希，确认根只有一个 ASI 且哈希等于本次真实生产目标，在两个独立空目录解压并从包内以相对路径只读核对安装资源。
- 自动回归不运行游戏、不写游戏目录、不改安全软件、不外发消息或更新跟踪器；包结构通过不能替代实机结论。

### 正式验收输入

| 环境变量 | 用途 | 缺失或非真实输入时 |
| --- | --- | --- |
| `LEONIDARADIO_PACKAGE_CMAKE` 或 `CMAKE_COMMAND` | 选择本机 CMake 3.24+ | 探测 PATH；不足时报错 |
| `LEONIDARADIO_PACKAGE_PYTHON` | 选择 Python，归档器要求 3.14.6 与 zlib 1.3.2 | 探测 PATH；版本不符时归档器拒绝 |
| `LEONIDARADIO_PACKAGE_SDK`（兼容 `LEONIDARADIO_VICEHOOK_SDK`） | 明确提供真实 ViceHook SDK 根目录 | 配置前报缺少真实 SDK 输入，要求目录包含 `inc/main.h` 与 `lib/ViceHook.lib` |
| `LEONIDARADIO_PACKAGE_GENERATOR`、`LEONIDARADIO_PACKAGE_GENERATOR_PLATFORM` | 可选，明确指定 MSVC 生成器与平台，例如 Ninja 或 Visual Studio 多配置生成器 | 未指定时使用 CMake 默认生成器；调用环境必须已能使用 C++20 MSVC |
| `LEONIDARADIO_PACKAGE_DEVELOPER_COMMAND` | 可选，指向 x64 环境初始化脚本，让子进程先加载该环境再调用 CMake | 未指定时不调用任何固定 IDE 路径，要求当前进程已有可用 MSVC |

正式两次干净构建需要真实生产源码与真实 SDK。SDK 是本机或验收机上的明确外部输入，不随测试包分发；没有该输入时不用替代 DLL 或模拟宿主冒充生产编译。集成根入口已合入后，正式验收从最终主干连续两次独立构建和打包；不将票工作树的 WIP 或临时产物当作最终生产输入。自动构建通过不代表 M8 实机通过，实测与跟踪器状态由主协调依据回传证据维护。

## 内容与可重复性

- `packaging/manifest.json` 是版本、归档文件名、资源映射、空目录与许可引用的单一来源。`docs/installation.md` 原样安装为 `LeonidaRadio/README.md`。
- `packaging/locales/{zh-CN,zh-TW,en}.json` 是随包正式插件词典，保留 89 项相同稳定键和正式产品文案，去掉离线 Demo、模拟资源、模拟警情等文案。每份词典固定 UTF-8 无 BOM、LF 换行的原始 SHA-256；安装和归档原字节复用。契约详情见 `packaging/locales/README.md`。原生加载、系统语言检测、回退、保存和即时切换由 `#17` 实现；`#50` 只发布实际可用资源，不宣称完成原生 i18n 运行时或人为依赖 `#17`。
- `demos/hud/Maple.ttf`、`demos/hud/LICENSE.txt` 原字节复用，另附项目 `LICENSE` 全文与 `native/resources/third_party/miniz/LICENSE` 原字节。除 ZIP 依赖合入的 vendored miniz 3.1.2 许可资产外，没有新增第三方包或下载依赖。
- 可重复性锁定范围：ZIP 归档器固定 Python 3.14.6、zlib 1.3.2、deflate 9 级、ZIP 时间 1980-01-01 00:00:00、条目排序、POSIX 权限、文件名编码与创建版本，不读取当前时间或本地时区；清单与三份词典固定原字节，字体与许可原字节取自仓库。生产 ASI 的可重复范围是同一 MSVC 工具集、同一 CMake 生成器与 SDK 输入、同一源码及固定的 Release `/O2 /Ob2 /DNDEBUG`、关闭增量链接 `/INCREMENTAL:NO` 与编译/链接 `/Brepro`，比较两次干净构建的 ASI 与 ZIP 摘要。不同 MSVC、SDK、CMake 或生成器版本之间不承诺相同 ASI 字节；本票不声称跨平台复现。
- 第三方 API 仅采用已有工具链能力：CMake `string(JSON)`、安装与测试环境属性，Python 标准库 `zipfile`。已通过 Context7 查阅 CMake 与 Python 官方文档，并用 GitHub MCP 读取公开 Kitware/CMake 文档核对对象遍历、`ENVIRONMENT_MODIFICATION` 与 `ZipInfo` 用法。没有新增运行库、依赖包、测试 ASI 或虚构资源。

## 人工待测

**需人工辅助测试 · M8 · 待实测**：在预装 ViceHook 的干净 Larp 模组目录解压测试包，记录 ZIP 和 ASI 的 SHA-256、游戏/ViceHook/插件版本、启动退出日志及资源与显示结果。原生界面语言显示与切换依赖 `#17` 接线；正式两次干净构建已有自动证据，M8 实机加载、资源显示与切换均未实测。没有实机证据时保留待测，不把自动检查记作实测通过。
