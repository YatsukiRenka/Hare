# 构建

## 一次性准备

```powershell
pwsh tools\install-deps.ps1     # 预编译 librime + Boost 源码 + output\data
cmd  /c tools\build-boost.bat   # 编译 Boost 静态库，约 10 分钟
cmd  /c tools\build-slint.bat   # 编译并缓存 Slint 1.19.1 C++ SDK（x64 + Win32）
```

## 版本与日常构建

版本号以仓库根目录的 [VERSION](../VERSION) 为唯一权威来源（`0.1.0`），由 `tools\hare-version.bat` 校验并派生 `VERSION_MAJOR`、`VERSION_MINOR`、`VERSION_PATCH`、`WEASEL_VERSION`、`WEASEL_BUILD`、`FILE_VERSION` 与 `PRODUCT_VERSION`（默认基于精确可达标签 `refs/tags/<version>` 计算提交偏移，无匹配标签时 `WEASEL_BUILD=0`）。`render.js` 以内容不变跳过写入的方式生成 `weasel.props`（仅将版本宏注入 `<ResourceCompile>` 以保留 PE 版本资源）与 `include/HareBuildVersion.h`（仅被 `RimeWithWeasel/RimeWithWeasel.cpp` 与 `WeaselDeployer/Configurator.cpp` 包含，隔离版本号变更的重编范围）。

```powershell
cmd /c tools\build-hare.bat                 # x64 + Win32 产品目标，Release
cmd /c tools\build-hare.bat tests           # x64 + Win32 完整解决方案（含全部 8 个 Release 测试工程）
cmd /c tools\build-hare.bat rebuild         # 全量重建产品目标
cmd /c tools\build-hare.bat installer       # 构建产品并打 NSIS 安装包
cmd /c tools\build-hare.bat installer-only  # 校验已有产物与 Lua 资源并直接打 NSIS 安装包（零 C++ 编译）
```

可通过环境变量控制单架构与并行度：`HARE_ARCH=x64`（或 `Win32`，留空为双架构）、`HARE_MSBUILD_PROCS`（默认 `2`）、`HARE_CL_MP_COUNT`（默认 `4`）。

产物落在 `output\`：`HareServer.exe`、`HareDeployer.exe`、`slint_cpp.dll`、`VCRUNTIME140.dll`、`HareSetup.exe`、`hare.dll`（Win32 TSF）、`harex64.dll`（x64 TSF），以及安装/卸载语言配置脚本 `WeaselLanguageProfile.ps1`；32 位可执行文件与对应运行时落在 `output\Win32\`；安装包落在 `output\archives\hare-<PRODUCT_VERSION>-installer.exe`。

**不要直接调用 `build.bat`**，它需要包装脚本准备的环境，见下。

## 统一验证入口

```powershell
# 日常开发：单次初始化 VS 环境，默认 x64 快速验证
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Fast -Changed
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Fast -Suite skins
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Fast -Suite slint
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Fast -Suite stage9 -Case workspace_deployment_exit_codes
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Fast -Suite live
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -InstallerOnly

# 原生 Slint 无头 UI 回归截图 + PE 延迟加载与清单哈希校验
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\test-settings-slint.ps1 -Arch Both

# 构建后 / 安装后实机冒烟与菜单资源一致性门禁
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\test-post-install.ps1 -Mode Build
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\test-post-install.ps1 -Mode Installed

# 发版前门禁：每架构单次 weasel.sln 全图构建 + 全 8 套双架构测试 + PE 校验 + 版本脚本测试 + 安装包
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Full
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\verify-hare.ps1 -Full -Stress
```

`tools\verify-hare.ps1` 启动时检测电源状态（电池供电时发出减速告警），并单次导入 Visual Studio 环境以消除重复初始化。单项套件也保留独立批处理入口（均支持 `HARE_ARCH=x64` / `Win32`）：

## 云同步核心测试

```powershell
cmd /c tools\test-cloud-sync.bat
cmd /c tools\test-cloud-sync.bat full   # 另加完整 x64、Win32 Release solution build
```

默认入口构建并运行 x64、Win32 的 Release `TestCloudSyncCore`，再定向编译两种架构的 Release `HareDeployer`；`full` 模式跳过重复的独立 `WeaselDeployer` 编译，直接执行完整的双架构 Release solution 构建。测试覆盖快照加密封装与名称认证、远端快照路径/重复冲突、S3 前缀规范化与返回键边界、本地条件创建，以及批量文件提交失败时的回滚和临时/备份文件清理。

## 皮肤核心与渲染测试

```powershell
cmd /c tools\test-skins.bat
cmd /c tools\test-skins.bat --stress    # 运行完整 10,000 × 3 帧持续稳定性压测
```

依次构建并运行 x64、Win32 的 Release `TestSkinCore` 与 `TestSkinRender`（所有步骤校验精确退出码 `0`）。测试覆盖 `skin.yaml` v1 扩展字段与安全路径隔离、`UIStyle` 与 IPC v1/v2 `skin` 线协议及超限降级一致性、搜狗 `.ssf`（ZIP / Skin v1 / 加密 Skin v3）与 `skin.ini` 语义导入、保注释 `weasel.custom.yaml` 补丁及回滚、皮肤面板控制逻辑与变帧时长 APNG 定位、基于 WARP Direct2D 的九宫格拉伸/平铺与立绘排版、纯 C++/WIC APNG 帧合成与跨皮肤 32 MiB 峰值预算、真实 `WeaselPanel` 窗口抓图与离屏预览逐像素一致性，以及持续帧渲染稳定性验证（默认快速模式 200 帧，`--stress` 或 `HARE_TEST_STRESS=1` 为 10,000 帧）。

## 设置启动与本地数据导入测试

```powershell
cmd /c tools\test-settings-import.bat
```

依次构建并运行 x64、Win32 的 Release `TestSettingsCore` 与 `TestUserDataImport`（严格校验精确退出码 `0`）。覆盖原生亮/暗/高对比度主题映射与 DWM 标题栏属性、`SettingsWorker` / `SettingsRime` 单线程惰性串行化与关闭清理、全部 7 个工作区原生控制器并发与草稿保护、`%APPDATA%\Hare` 目录解析与 Plum 批处理隔离、导入扫描硬排除与安全校验、无外部覆盖竞态的文件事务与日志回滚、受检命名管道维护握手、`import.*` 协议，以及隔离多进程真实 `librime 1.19.0` 词库快照恢复与云同步零调用计数校验。脚本直接调用 MSBuild，不调用上游 `build.bat`。

## 符号候选实库测试

```powershell
cmd /c tools\test-symbols.bat
```

先调用 `tools\stage-hare-data.bat` 将 `share\lua\hare\{symbols,symbols_data}.lua` 校验暂存至 `output\data\lua\hare\`，再构建并运行 x64、Win32 的 Release `TestSymbolCandidates`（严格校验精确退出码 `0`）。测试在独立子进程中加载对应架构真实 `librime 1.19.0` + 内嵌 Lua 5.4，覆盖 0–20 序数与联想符号首页末位插入、`F8`（及 `F6`–`F9`）展开与退出、已确认前缀保留、真实 `luna_pinyin` 与双拼候选文本匹配、非学习型零词库污染、用户目录 `lua\hare\symbols_data.lua` 覆盖与异常数据回退、带 SHA-256 指纹的受管补丁与三级传递依赖部署回滚，以及 `symbols.*` 桥接校验。脚本直接调用 MSBuild，不调用上游 `build.bat`。

## 配置与现代化设置面板测试

```powershell
cmd /c tools\test-stage9.bat
```

构建并运行 x64、Win32 的 Release `TestStage9Core`，并定向编译两种架构的 Release `HareDeployer`（严格校验精确退出码 `0`）。测试在独立子进程中加载对应架构真实 `librime 1.19.0` + 内嵌 Lua 5.4，覆盖：

- 原生 Slint UI 模块（`WeaselDeployer/slint/*.slint`）完整性、UTF-8 校验与 6 导航分区 + 词典管理子视图契约、保注释 YAML 补丁（含流式/块级序列、未归属空行注释拒绝与单元素块序列）及 64 KiB 流式 CNG SHA-256 锁句柄原子发布/回滚
- Lua 模块（`lua_processor`/`lua_filter`/`lua_translator`、星号模块与子组件）与 `switches` 发现、原位索引置空可逆启停及与 Stage 8 混合编辑
- 基于 `RimeLeversApi` 的方案发现、启用排序、热键/每页候选数、Stage 8 展开键冲突检测（含未编译基础方案叠加与锁内漂移复验）、一键受检重新部署、窗口内原生词典管理互斥锁保持与白名单外部工具目录证据分级
- DirectWrite 系统字体枚举与复合字体表达式保留、WARP Direct2D 离屏实时预览与部署后样式逐像素一致性（`mismatched_pixels == 0`）
- 24 项内置通用描述符、`hare-settings.yaml` v1 发现与安全边界校验、跨页统一搜索、3,072 字节分片高级 YAML 编辑器及部署后序列精确顺序回读、单目标恢复解锁与跨方案草稿保护
- 基于 `librime 1.19.0` 规则的 `config_version` 受保护基础文件冲突判定、`Configurator::UpdateWorkspace` 部署退出码与输入指纹校验，以及多语言任务栏菜单资源一致性

脚本支持 `--case <name>` 定向运行单个子用例，并支持 `HARE_SKIP_DEPLOYER=1` 跳过重复编译 `HareDeployer`。

## 版本与安装脚本测试

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File test\TestHareVersion.ps1
```

验证 `tools\hare-version.bat`（标签计数、边界校验、`numeric` 模式）、`update\bump-version.{ps1,sh}`、`render.js` 内容不变跳过写入、`tools\verify-hare.ps1 -Changed` 套件路由以及 `output\install.nsi` 静态安全检查。

## 工具链

| 组件 | 版本 / 位置 | 说明 |
|---|---|---|
| Visual Studio | 2026 Enterprise 18.10.1 | 包装脚本用 `vswhere` 自动定位 |
| 平台工具集 | **v145**（MSVC 14.51） | 见下方「工具集命名」 |
| Windows SDK | 10.0.26100.0 | |
| Boost | 1.91.0，静态，`vc145` 标签 | 只编 serialization 与 thread |
| librime | 预编译，librime 1.19.0 | 不从源码构建 |
| Slint SDK | 1.19.1，`deps\slint\1.19.1` | 由 `tools\build-slint.bat` 从固定源码提交编译并缓存 `host\x64\bin\slint-compiler.exe`、`{x64,Win32}` 头文件/导入库/`slint_cpp.dll`/`redist\VCRUNTIME140.dll` 及 `manifest.json`（仅 `winit` + `software` + `accessibility` + `fluent`） |
| libyaml | 0.2.7，`third_party\libyaml` | MIT，编入静态库 `HareThirdParty.lib`，用于受限 YAML 解析、行/列诊断与源跨度定位 |
| miniz | 3.1.2，`third_party\miniz` | MIT 只读 ZIP 子集，编入静态库 `HareThirdParty.lib`，用于 `.ssf` 受限解包 |
| argon2 | `third_party\argon2` | 编入静态库 `HareThirdParty.lib`，用于云同步口令密钥派生 |
| `HareThirdParty.lib` | `third_party\HareThirdParty.vcxproj` | 17 个第三方 C 源码（`libyaml` 8 + `miniz` 3 + `argon2` 6），`WPO=false`、`/MT`/`/MTd`、`NotUsing` PCH；仅由 `RimeWithWeasel`、`HareDeployerCore`、`WeaselDeployer` 及相关测试引用，`WeaselTSF` 不引用 |
| `HareDeployerCore.lib` | `WeaselDeployer\HareDeployerCore.vcxproj` | 纯 C++17、无 ATL、无 Slint 的 Deployer 业务与原生控制器核心（含 `UserDictionaryService` 与 `SettingsSession`），`WPO=false`、`/MT`/`/MTd`、`NotUsing` PCH；`WeaselDeployer.vcxproj` 保留 `WholeProgramOptimization=true`、`/OPT:REF`、`/OPT:ICF` 并延迟加载 `slint_cpp.dll` |

VS 组件要求：「使用 C++ 的桌面开发」工作负载 + **C++ ATL** + **C++ MFC**（组件 ID `Microsoft.VisualStudio.Component.VC.ATLMFC`）。ATL 供 C++ 代码使用，MFC 只为资源脚本提供 `afxres.h`。

## 环境陷阱

这三条与 weasel 本身无关，是构建环境的特性，绕不开。

### `NoDefaultCurrentDirectoryInExePath`

某些 shell 会设置这个变量，cmd 于是不再从当前目录解析批处理。三处会因此失败：`build.bat` 的 `call env.bat`、Boost 的 `bootstrap.bat`、Boost 内部的 `guess_toolset.bat`。症状是 `'xxx.bat' is not recognized as an internal or external command`，极具误导性。

`tools\` 下的包装脚本开头都会清掉这个变量。**这是必须通过包装脚本构建的主要原因。**

### 工具集命名

`MSBuild\Microsoft\VC` 下的目录名是 **Visual Studio 版本号**，不是工具集名。VS2022 对应 `v170`，VS2026 对应 `v180`。而实际的 `PlatformToolset` 值在 `MSBuild\Microsoft\VC\v180\Platforms\x64\PlatformToolsets\` 下，VS2026 只有一个：**`v145`**。

填错会得到 `MSB8020: 无法找到 v180 的生成工具`。`env.bat` 里 `PLATFORM_TOOLSET=v145`，全部 54 处 vcxproj 通过 `$(PLATFORM_TOOLSET)` 变量引用它，不需要逐个修改工程文件。

### `afxres.h`

资源脚本 `#include "afxres.h"`，该头文件随 MFC 分发，缺失时报 `RC1015`。装上 MFC 组件即可。

不想装 MFC 的话，可以在 `include\afxres.h` 放一个转向 Windows SDK `<winres.h>` 的垫片：资源脚本用引号包含，会搜索 `.rc` 的 `AdditionalIncludeDirectories`，其中含 `$(SolutionDir)\include`。

注意 `INCLUDE` 环境变量对此无效——MSBuild 的 VC targets 会用 `IncludePath` 属性覆盖它，垫片必须落在工程的包含路径上。

### vswhere 与 prerelease

`vswhere` 默认只返回「完整可用」的实例，Visual Studio 2026 被标记为 prerelease，因此**必须加 `-all -prerelease`** 才能查到。漏掉这两个参数会挑中不带 ATL 的 Build Tools 实例，症状是 `atlbase.h` 找不到。

`tools\` 下的脚本不查组件 ID（VS2026 不上报 `VC.ATL`），而是直接检查 `VC\Tools\MSVC\*\atlmfc\include\atlbase.h` 是否存在来选实例。

### MSBuild 文件跟踪

全部构建与测试脚本默认启用 `TrackFileAccess=true` 并配合 `/m:2 /p:CL_MP=true /p:CL_MPCount=4`（不使用 `UseMultiToolTask`），配合 `render.js` 内容稳定写入与 `include/HareBuildVersion.h` 版本宏隔离实现真增量构建。在较旧的 Visual Studio 2026 18.9 环境中若遇到 `Tracker.exe` 退出后 `CL.exe` 挂起，可设置环境变量 `HARE_TRACK_FILE_ACCESS=false`（或 `0`）临时关闭文件跟踪。

### 批处理文件必须是纯 ASCII

`tools\*.bat` 中出现非 ASCII 字符（例如中文破折号）会在 OEM 代码页下被拆解，导致 `rem` 注释行被当作命令执行，报出一串莫名其妙的 `'xxx' is not recognized`。

## 依赖细节

### librime

`get-rime.ps1 -use dev` 下载版本命名的预编译发布包（`rime-<版本>-Windows-msvc-*.7z` 与 `rime-deps-<版本>-Windows-msvc-*.7z`）并铺好 `include\rime_*.h`、`lib\rime.lib`、`lib64\rime.lib`、`output\rime.dll`、`output\Win32\rime.dll`、`output\data\opencc\`。整条 CMake 链因此可以绕开——本项目不修改 librime。

**副作用**：该脚本会杀掉正在运行的 `WeaselServer`。如果机器上装着小狼毫并正在使用，输入法会中断，需要手动重启它。

### Boost

weasel 直接使用 `boost::serialization`（`text_oarchive` / `text_woarchive`）和 `boost::thread`，都需要编译，不是纯头文件。其余 Boost 组件由预编译的 librime 自带，无需再编。

工程通过 `$(BOOST_ROOT)` 取头文件、`$(BOOST_ROOT)\stage\lib` 取库，所以 b2 必须用 `stage` 目标。x64 与 Win32 的库带不同架构标签，可以共存于同一个 `stage\lib`。

上游的 `install_boost.bat` 依赖 `aria2c` 和 `7z`，两者常常缺失，`tools\install-deps.ps1` 改用 curl 下载并自动寻找 7z。

### Slint 1.19.1 SDK

`tools\build-slint.bat`（调用 `tools\build-slint.ps1`）使用 Rust MSVC 工具链（`x86_64-pc-windows-msvc` 与 `i686-pc-windows-msvc`）及 VS 自带的 CMake/Ninja，将固定提交的 Slint `v1.19.1` 编译安装至 `deps\slint\1.19.1\`：

- `host\x64\bin\slint-compiler.exe`：构建期 `.slint` → C++ 头文件编译器（随 SDK 缓存，不随安装包分发）。
- `{x64,Win32}\bin\slint_cpp.dll`、`{x64,Win32}\redist\VCRUNTIME140.dll`：运行时载荷，`WeaselDeployer\Slint.targets` 暂存至 `output\` 与 `output\Win32\`，`build.bat` 打包前校验 PE 机器类型与 `manifest.json` SHA-256。
- `HareDeployer.exe` 通过 `/DELAYLOAD:slint_cpp.dll` 延迟加载设置界面运行时；`/dict` 等非 `/settings` 命令行子命令不加载 `slint_cpp.dll`。`HareServer.exe`、`hare.dll`、`harex64.dll` 与 `HareSetup.exe` 不依赖 Slint。

MSBuild 不会在日常构建中调用 Cargo 或联网下载依赖；若缺少缓存的 SDK，会报错并提示运行 `tools\build-slint.bat`。

### 原生 UI 测试（`TestSettingsSlint`）

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File tools\test-settings-slint.ps1 -Arch Both
```

使用 Slint 无头 `SoftwareRenderer` 离屏渲染全部设置界面与交互状态（输出 41 张 150% DPI PNG 至 `.temp\settings-slint\`），并校验双架构 `HareDeployer.exe` 仅延迟加载 `slint_cpp.dll`、其余产品二进制零 Slint 导入，以及暂存运行时与 `manifest.json` 的 PE 机器类型和 SHA-256 一致。

### output\data

`build.bat` 检查 `output\data\essay.txt` 与 `output\data\opencc\TSCharacters.ocd*`，缺失则调用 plum 联网拉取词库。从任何已安装的小狼毫的 `data` 目录拷贝过来即可跳过这一步。

## 上游同步

```
upstream    https://github.com/rime/weasel.git
分支        main
上游同步点  3c7b5a5（rime/weasel 0.18.0 及后续修复）
```

用 **merge 而非 rebase**，保留改动历史，冲突时只需处理紫毫碰过的那几处。

改动集中度是可维护性的关键：新功能尽量写进新文件，在上游文件里只留一个调用点。
