# 路线

阶段顺序有意为之：先做落在低频文件上的云同步，用它把工具链、WebView2 嵌入、配置读写这些基础设施验证一遍，再去碰高频改动的渲染路径。

## 上游改动频率

决定改动落点时的核心依据。冲突只发生在改动行附近，但文件越活跃，风险越高。

| 文件 | 最近 25 次提交跨度 | 频率 |
|---|---|---|
| `WeaselDeployer/Configurator.cpp` | 2012-05 → 2025-01，十三年 | 近年每年 1–2 次 |
| `WeaselUI/WeaselPanel.cpp` | 2024-01 → 2026-02，25 个月 | 约每月 1 次 |

因此云同步几乎零风险，图片皮肤需要把改动面压到最小。

## 阶段一：地基（完成）

- 克隆 rime/weasel，`origin` 改名 `upstream`，工作分支 `main`（最初分叉基点 `f9203ca`，与 `upstream/master` 同步至 `3c7b5a5` / Weasel `0.18.0`）
- 预编译 librime、Boost 1.91.0 静态库、`output\data` 就位
- `env.bat` 与 `tools\` 下的包装脚本
- 基线构建通过：x64 与 Win32，0 错误

## 阶段二：改名（完成）

| 位置 | 内容 | 状态 |
|---|---|---|
| `include/WeaselConstants.h` | `WEASEL_CODE_NAME` → `Hare`，`WEASEL_REG_KEY` → `Software\Rime\Hare` | 完成 |
| `WeaselTSF/Globals.cpp` | 四个 GUID 全部重新生成 | 完成 |
| 各 `*.vcxproj` | 产物改为 `HareServer.exe`、`HareDeployer.exe`、`HareSetup.exe`、`hare.dll`、`harex64.dll` | 完成 |
| `WeaselSetup/imesetup.cpp` | `has_installed()` 检查 `System32\hare.dll` | 完成 |
| `WeaselTSF/Register.cpp` | ARM64 重定向 DLL 名 | 完成 |
| `output/install.nsi` | 安装目录 `hare-<版本>`、开始菜单组、文件清单、卸载项、注册表、安装包文件名 | 完成 |
| 各 `*.rc` | 显示字符串、菜单文案、版本资源、`FILE_NAME` | 完成 |
| `include/WeaselUtility.h` | `get_weasel_ime_name()` 返回「紫毫」/ Hare；日志目录 `%TEMP%\rime.hare`；UI 语言注册表键 | 完成 |
| `RimeWithWeasel.cpp`、`Configurator.cpp` | `app_name` 为 `rime.hare`，错误提示里的日志路径 | 完成 |

`installation.yaml` 的 distribution 字段不需要单独改：`distribution_name` 取自 `get_weasel_ime_name()`，`distribution_code_name` 取自 `WEASEL_CODE_NAME`，两者都已改。

刻意保留未改的三处：`resource\weasel.ico` 图标文件名（美术资源，换图时再说）、注册表值名 `WeaselRoot`（住在 `Software\Rime\Hare` 下，与官方无冲突，改它要牵动四处代码却零收益）、命令行参数 `/weaseldir`（内部参数，不可见）。

产物改名的做法：三个 exe 工程的 `<OutputFile>` 原本写死 `$(ProjectName)`，改为 `$(TargetName)`，再在各工程 `Microsoft.Cpp.targets` 导入之前插一个无条件的 `<PropertyGroup>` 设定 `TargetName`。这样上游的默认行为不变（`TargetName` 默认等于 `ProjectName`），改动面只有两处。WeaselTSF 则是直接改它原有的 `TargetName` 与 `OutputFile`。

`.rc` 文件是 UTF-16LE 编码，按字节直接编辑会损坏文件，需要用支持该编码的方式读写。

系统级标识（GUID、互斥体、管道、服务名、注册表键等）必须全部独立，完整清单见 `docs/DESIGN.md` 的「共存所需的独立标识」。

**验收已通过**：紫毫与小狼毫的输入法配置文件同时出现在 zh-Hans-CN 的输入法列表中，`HareServer` 与 `WeaselServer` 可同时运行，紫毫部署时读取的是共享的 `D:\App\Rime\UserData`，日志独立在 `%TEMP%\rime.hare`。

新的 GUID：

```
c_clsidTextService          {F158648F-2429-4760-B7DB-3A9117E71847}
c_guidProfile               {3EEA6D3E-1DD4-42AC-8E6A-A4501E1D2FB3}
c_guidLangBarItemButton     {CD262B19-B159-40FD-8151-588C4402FE1A}
c_guidDisplayAttributeInput {E17A8C85-D946-468B-8606-07F7C0BD179A}
```

验收：安装后语言栏中「紫毫」与「小狼毫」并列出现，各自独立工作，紫毫读取同一个用户目录。

## 阶段三：自动更新指向自身

改 `WeaselServer/WeaselServer.rc` 的四条 `APPCAST` 资源与 WinSparkle 注册表路径，生成 EdDSA 密钥对，公钥编入可执行文件，私钥进 GitHub Secrets。复用 `update/` 下现成的 appcast 与 `bump-version.ps1`，由 GitHub Actions 在打 tag 时发布到 GitHub Pages。

## 阶段四：云同步

入口是 `WeaselDeployer/Configurator.cpp` 的 `SyncUserData()`，在其前后各接一段，本体逻辑写进新文件，上游文件只留一个调用点。

推进次序：

1. **本地目录后端**跑通完整链路。**已完成**：`WeaselDeployer/CloudSync.h` 与 `CloudSync.cpp`，在 `SyncUserData()` 里前后各一个调用点。第一版只搬运 `*.userdb.txt`，配置与皮肤留到第 6 步——它们需要 YAML 校验，是另一件事。
2. HTTP 层与 SigV4，接上 R2 直连。**已完成**：`CloudHttp.h/.cpp`（WinHTTP + CNG 的 SHA-256、HMAC-SHA-256、DPAPI）与 `S3Backend.h/.cpp`。凭证以 DPAPI 加密后存为注册表 `REG_BINARY`。
3. 加密层。**已完成**：`CloudCrypto.h/.cpp`。Argon2id 用 `third_party/argon2/` 的参考实现（CC0 / Apache-2.0 双授权），AES-256-GCM、随机数、DPAPI 走 CNG。
4. WebDAV 与 Worker 代理两个后端。**代码完成，已有服务行为做过开发机手工验证**：坚果云会忽略 `If-None-Match: *` 并覆盖旧内容，新客户端现已在正式密钥 PUT 前用非敏感对象识别并安全拒绝；旧 Worker 同样会在正式 PUT 前被能力握手拒绝。新版 Worker 已部署到 Cloudflare，线上验证确认能力标记精确匹配、第二次条件 PUT 返回 412、探针内容保持且 `keys/dek.bin` 前后不变。实现位于 `WebDavBackend.h/.cpp`、`WorkerBackend.h/.cpp` 与 `worker/`。
5. 一键部署按钮：仓库公开后，`Deploy to Cloudflare` 会读 `worker/wrangler.jsonc` 自动创建并绑定 R2 桶。
6. 配置与皮肤纳入同步范围，含 YAML 校验、时间戳备份与校验通过后的自动部署。

配置存放在注册表 `HKCU\Software\Rime\Hare\CloudSync`。`Backend` 取 `localdir` / `s3` / `webdav` / `worker` 之一，其余键按后端而定：`LocalDir`；`Endpoint`、`Bucket`、`Prefix`、`AccessKeyId`、`SecretAccessKey`；`DavUrl`、`DavUsername`、`DavPassword`；`WorkerUrl`、`WorkerToken`。凭证一律是 DPAPI 加密后的 `REG_BINARY`，其余是 `REG_SZ`。这些**不放在 Rime 用户目录**，**不放在 Rime 用户目录**——那个目录本身要被同步，把凭证放进去等于上传密钥，还会形成「先拉配置才能拿到凭证」的循环依赖。

验收记录：伪造设备的快照分别放进本地目录后端与 Cloudflare R2，同步后其词条（`紫毫 c=9`、`望舒 c=6` 等）出现在本机导出的快照里，与本机原有词条并存；上传的对象只有 `*.userdb.txt`，配置文件与 `replacer.userdb.txt` 按规则排除。

`tools\s3.ps1` 可用来检查桶内容（`list` / `get` / `put` / `delete` / `purge`）。endpoint、桶名、Access Key 与前缀可走参数或 `HARE_S3_*` 环境变量；Secret 只接受 `SecureString` 参数或安全提示输入，脚本本身不含任何密钥。

后端接口只负责「按名字存取字节」（`List` / `Get` / `Put` / `PutIfAbsent`），目录遍历、文件过滤与加解密全部收在 `CloudSync.cpp`。这样加了新后端也不可能漏掉加密，而不是每个后端各写一遍。`PutIfAbsent` 专用于唯一的数据密钥：本地目录用同卷临时文件加不覆盖重命名，S3 用服务端条件写；WebDAV 会先用保留的非敏感对象实测 `If-None-Match: *` 是否真能阻止覆盖，不支持就拒绝建钥；Worker 先完成协议能力握手，再把同一条件原子传给 R2。

密钥经设置面板的主密码框建立：存储已有 `keys/dek.bin` 时用密码解开，没有时生成随机 DEK 并以 create-if-absent 发布；并发建钥时只有一个设备能创建，其他设备读取并采用远端胜者，任何路径都不会覆盖已经存在的密钥。DEK 随后用 DPAPI 缓存在本机。主密码不经命令行。实测 Argon2id（m=64MB, t=3, p=1）单次派生约 2.4 秒。

开发机手工验收记录（2026-08-19）：用当前 R2 账号的新 S3 凭据直接执行产品后端并发验收，同一新对象的两个 `S3Backend::PutIfAbsent` 恰好一个创建、一个返回已存在，第三次仍返回已存在；GET 内容等于两个竞争者之一，List 能看到对象，随机缺失对象返回 404。旧凭据得到的 `403 AccessDenied` 因而确认是授权问题，不是 SigV4 实现问题；这项线上验收不属于 `tools\test-cloud-sync.bat` 的自动测试范围。

验收记录（加密）：上传后的对象不含任何可读词典标记；把 `installation.yaml` 的 `installation_id` 改成另一个值以模拟新设备后同步，另一台设备的密文快照被正确拉回、解密并合并。

**deployer 侧的诊断日志默认关闭**：Weasel 侧的 `LOG()` / `DLOG()` 通过 `OutputDebugString` 输出，并受 `HKCU\Software\Rime\Hare` 下的诊断日志级别控制；`librime 1.19.0` 使用内置日志门面而非 glog。云同步的错误信息因此依靠返回值与外部观察判断，诊断信息要面向用户展示时，仍走 GUI 而不是调试日志。

依赖上保持克制：HTTP 用 WinHTTP、加解密用 CNG，都是系统自带；不引入 OpenSSL 或 libcurl，每多一个第三方库就多一层上游合并的负担。

阶段四的加密词库同步核心链路可用。判定为不成立的结论与其证据记在 [REVIEW-NOTES.md](REVIEW-NOTES.md)，动这块代码前先读。

`tools\test-cloud-sync.bat` 会构建并运行 x64、Win32 的 `TestCloudSyncCore`，再定向编译两种架构的 Release `HareDeployer`；加 `full` 会追加完整双架构 Release solution build。它覆盖快照 envelope 与名称认证、远端名称/路径冲突、S3 前缀边界、本地条件创建，以及批量文件提交失败时的回滚和临时/备份清理；不调用会清理日志的上游构建脚本。

拉取会先把本轮全部对象下载、认证、解密并校验到内存，确认整批有效后才提交本地文件；本地提交先完整落临时文件，任一替换失败会反向恢复已经替换的目标。若 Windows 拒绝回滚替换或提交后的备份清理，事务返回 `kRecoveryRequired` 并把旧内容保留为目标旁的 `.hare.bak.*`，不把恢复材料静默删掉。

阶段四仍有两项开放工作：

- **主密码轮换路径**。存储已有包装密钥时，`SetUpDataKey` 只把输入当作解包密码；输入新密码只会得到解包失败，没有「旧密码解包 DEK、用新密码重新包装」的流程。
- **S3 兼容存储的 Region 设置**。R2 接受 SigV4 scope 中的 `auto`，其他 S3 兼容端点要求自己的真实 region；固定 `auto` 会让这些端点拒绝签名。

## 阶段五：WebView2 设置面板

同步配置、连接测试、密钥建立、手动同步与同步计划都由设置面板提供。面板通过通用多标签外壳（`window.HareShell`）承载「云同步」「外观」「方案与部署」「插件与开关」「通用设置」「数据导入」六套视图，共用同一套防白屏 WebView2 宿主（`SettingsAppearance`、`panel.ready` 与 4s/15s 受限显窗、`SW_HIDE` 显窗复核）、`U+001F` 消息桥，以及单线程可 `Join()` 的 `SettingsWorker` + 惰性 `SettingsRime`（默认打开「云同步」不阻塞在 `librime` 初始化上）。

阶段五仍有一项开放工作：**zxcvbn 风格的弱密码检查**。`docs/DESIGN.md` 要求拦截可预测密码，宿主只执行最短 10 位校验；`HareDeployer.exe` 的依赖层允许把许可兼容的词频表作为纯数据放进 `third_party/`，因此该检查有符合依赖边界的落点。

入口：托盘菜单「紫毫设置」，开始菜单「【紫毫】紫毫设置」，或 `HareDeployer.exe /settings`。面板本体在 `WeaselDeployer/SettingsPanel.h/.cpp`、`SettingsAppearance.h/.cpp`、`SettingsWorker.h/.cpp`、`SettingsRime.h/.cpp` 与 `WeaselDeployer/settings.html`，配置的写入侧在 `CloudSync.cpp`（`SyncConfig::Save`、`SaveSyncSchedule`、`TestBackend`），上游文件里只有 `WeaselDeployer.cpp` 的一个优先分发分支和 `WeaselServerApp.cpp` 的两处调用。

**主密码只经面板的密码框进入进程。** `/cloudkey:<密码>` 不是受支持的入口，避免命令行向同机其他进程暴露密码。

几个决定：

- **页面作为资源编入可执行文件**（`IDR_SETTINGS_PAGE`，`RCDATA`），用 `NavigateToString` 加载。不落地成文件就不必改安装脚本的文件清单，也没有「面板去读安装目录里的 HTML」这条可被替换的路径。
- **WebView2 的用户数据目录显式指向 `%LOCALAPPDATA%\Hare\WebView2`**。默认位置是可执行文件旁边，即安装目录，标准用户写不进去。
- **只静态链接 `WebView2LoaderStatic.lib`**，不随产物分发任何 DLL。运行时本身 Windows 11 自带，Windows 10 上缺失时面板报 `IDS_STR_NO_WEBVIEW2` 并退出，而不是静默失败。
- **消息桥不用 JSON**。传的是一条扁平记录，格式为单元分隔符隔开的 `key=value`，值按 `encodeURIComponent` 的规则百分号编码。为十几个短字符串引入一个 JSON 库，代价是每次上游合并都要多带一个依赖。
- **凭证不回传给页面**。页面只知道某项凭证「已保存」，输入框留空即表示不改动。
- **面向用户的文案全部在页面里**，宿主只回报状态码（`test_ok`、`key_wrong_password` 等）。这样 C++ 源码里没有一个非 ASCII 字面量，也不必在三份 `.rc` 语言块之间同步措辞。
- **换存储才丢弃本机缓存的数据密钥**，换凭证不丢。密钥属于存储，而轮换 access key 仍是同一个存储，此时要求重新输入主密码是无谓的。
- **同步范围的多选项暂不提供**。同步范围只有词库快照，配置与皮肤要等阶段四第 6 步；摆出一个不起作用的开关比没有这个开关更糟。

同步计划（间隔、启动时同步）落在 `WeaselServer/SyncScheduler.h/.cpp`：常驻进程才挂得住定时器，`HareDeployer` 是一次性的。定时器**每次到点都重读注册表**，因此在面板里改间隔不需要重启服务端。不挂退出钩子——注销时进程是被杀掉的，钩子不可靠。

`Configurator::SyncUserData()` 区分两种失败：Rime 自身的合并失败返回 1，云端拉取或发布失败返回 `kCloudSyncFailed`（2）；调用方必须把云端发布失败保留为可见结果。

验收记录（对 Cloudflare R2 实测）：面板打开后正确显示注册表里已存的 S3 配置、凭证显示为「已保存」、设备标识与快照目录取自 `installation.yaml`；「测试连接」对 R2 返回成功；「保存」写回后 `DataKey` 保留、凭证二进制未变；切到本地目录后端并保存，`DataKey` 按预期被清除而 S3 各字段仍在；用错误的主密码「建立密钥」返回「密码不对」且云端密钥与本机缓存都未被改动；「立即同步」返回成功。定时器把间隔设为 1 分钟后，`HareServer` 在启动后约 25 秒拉起一次 `HareDeployer /sync`，此后每分钟一次，快照文件的时间戳随之推进。

## 阶段六：图片皮肤与皮肤面板（完成）

在保持单窗口 Direct2D / DirectComposition 管线与三级依赖边界的前提下，完成静态图片皮肤、`.ssf` 图片导入与 WebView2 皮肤面板的端到端落地：

- **共享契约与 IPC 线协议**：`include/HareSkinStyle.h`、`include/HareSkinWire.h`、`WeaselIPC/HareSkinWire.cpp`、`WeaselIPC/SkinDeserializer.h/.cpp`（在上游 `Deserializer.cpp` 与 `Styler.cpp` 留单一调用点）。`UIStyle` 的 Boost 序列化归档字节布局保持不变，皮肤数据通过独立的可选版本化单行动作 `skin=<record>` / `skin=0` 在 64 KiB 管道响应剩余空间内传输，溢出时安全降级不截断候选。
- **受限 YAML 与皮肤配置**：静态引入 `third_party/libyaml/`（`0.2.7`，MIT，仅编入 `RimeWithWeasel` 与 `TestSkinCore`），实现 `RimeWithWeasel/SkinYaml.h/.cpp`（严格字节/深度/标量上限、拒绝重复键/别名/标签/合并键并保留精确 UTF-8 字节跨度）与 `RimeWithWeasel/SkinConfig.h/.cpp`（`skins/<id>/skin.yaml` v1 解析、用户目录完全遮蔽共享目录、`dark:` 逐字段继承与 `weasel.custom.yaml` 颜色覆盖优先级）。
- **单窗口静态渲染与共享离屏预览**（零第三方库，仅 Windows 系统原语）：`include/HareSkinPreview.h`、`WeaselUI/SkinGeometry.h/.cpp`、`WeaselUI/SkinSource.h/.cpp`、`WeaselUI/SkinCompositor.h/.cpp`、`WeaselUI/SkinScene.h/.cpp`、`WeaselUI/PreviewRenderer.h/.cpp`。实窗 `WeaselPanel` 与离屏 `PreviewRenderer` 共用 `SkinScene` 的 9 步场景绘制；支持九宫格半像素纹素中心钳制、81 组锚点×枢轴立绘溢出定位（以候选主体锚定光标、屏蔽溢出区命中与滚轮）、`FullScreenLayout` 字号拟合上限与回退，以及 `ResetPreviewGraphicsResources()` 退出清理。
- **`.ssf` 导入、皮肤库与受检部署事务**：静态引入 `third_party/miniz/`（`3.1.2` 只读 ZIP 子集，MIT，仅编入 `WeaselDeployer` 与 `TestSkinCore`），实现 `WeaselDeployer/SkinImporter.h/.cpp`（中央目录全量预检、只抽静态图片并 WIC 重编码为规范 PNG、不解析搜狗布局参数）、`WeaselDeployer/SkinCatalog.h/.cpp`、`WeaselDeployer/SkinStore.h/.cpp`（不可变 GUID 资产文件名、原子目录发布、基于 `SkinYaml` 精确源跨度的保注释 `weasel.custom.yaml` 补丁、三态文件哈希并发冲突检测与失败回滚）及 `Configurator::DeploySkinConfiguration()`。
- **WebView2 皮肤面板**：`WeaselDeployer/SkinPanel.h/.cpp` 与 `WeaselDeployer/skin-panel.{html,css,js}` 作为 `RCDATA`（`IDR_SKIN_PANEL_{HTML,CSS,JS}`）嵌入 `settings.html`，与「云同步」视图零回归共存；提供缩略图墙、受信任 `ICoreWebView2File` 拖放与原生文件选择、`.ssf` 素材画廊、九宫格原图切边检视、立绘拖拽与方向键微调、亮/暗覆盖继承标识、版本校验保存/应用，以及由 `PreviewRenderer` 渲染的实时 `blob:` PNG 预览。

**测试与验收记录**：

- `tools\test-skins.bat`（x64 与 Win32 Release `TestSkinCore` + `TestSkinRender`，严格校验精确退出码 `0`）与 `tools\test-cloud-sync.bat full` 全量通过。
- `TestSkinCore` 覆盖安全路径与重解析点拒绝、manifest 与颜色覆盖优先级、Wire 编解码与 64 KiB 溢出降级、Boost `UIStyle` 字节级一致性、`.ssf` 防护极限、保注释 YAML 补丁与并发冲突/回滚，以及面板控制器的延迟关闭、异常与投递失败恢复和草稿版本校验。
- `TestSkinRender`（WARP Direct2D）验证九宫格无跨缝渗透、实窗与离屏预览逐像素一致（`mismatched_pixels == 0`）、立绘溢出定位与滚轮隔离、全屏大内边距有限收敛，以及 10,000 帧普通样式与皮肤样式对比稳定性（GDI/USER 句柄无增长、工作集增量约 1 MiB）。
- 依赖审计确认 `hare.dll` 与 `harex64.dll` 零 `libyaml`/`miniz`/`librime`/`WebView2` 依赖，`HareServer.exe` 零 `miniz`/`WebView2` 依赖；皮肤面板经多视口/DPI/暗色与实机 WebView2 截图评审及独立全量代码审查通过。

第一版全静态；动图与过渡动画留待后续在既有三层结构上接入定时器实现。

## 阶段七：独立用户目录与数据导入（完成）

共用用户目录的代价已经实测验证：**两个发行版的 librime 版本不同**（紫毫 1.19.0，小狼毫 1.13.1），`installation.yaml` 每次切换都会触发全量词典重建；用户词库 LevelDB 持排他锁，两者无法同时工作。

紫毫现已全面切换为**默认独立用户目录 `%APPDATA%\Hare`**，并提供端到端本地数据迁移与词库快照恢复：

- **统一目录解析（零第三方依赖）**：`include/HareUserDirectory.h` 统一服务 `WeaselSetup`、`WeaselServer`、`WeaselDeployer`、`RimeWithWeasel`、`WeaselUI/SkinSource.cpp`、`WeaselTSF/LanguageBar.cpp` 与 `output/rime-install-config.bat`（含延迟展开下 `!` 路径防护与 `SwitcherSettingsDialog` 启动预检）。缺失或空注册表值解析为 `%APPDATA%\Hare`，已有 `RimeUserDir` 覆盖（含 `REG_EXPAND_SZ`）在运行与升级中保持原样；设置会话绑定单一目录并在导入、皮肤部署与手动同步前拦截外部目录漂移。
- **受信任发现与安全扫描**：`WeaselDeployer/UserDataImport.h/.cpp` 与共享 `WeaselDeployer/UserDictionarySnapshot.h/.cpp` 支持自动探测小狼毫目录与原生文件夹选择器（`IFileOpenDialog` `FOS_PICKFOLDERS`），拒绝重解析点/硬链接/双向目录重叠/与官方共享目录直接导入；硬排除（`build/`、`trash/`、`*.userdb/`、`installation.yaml`、`weasel.yaml`、`default.yaml`、日志/备份等）在全部深度优先于白名单；Lua 与 `.gram` 需显式勾选；`libyaml` 校验配置并解析依赖。
- **原子文件事务与受检快照恢复**：`WeaselDeployer/ImportFileTransaction.h/.cpp` 在 `<HareUserDir>\.hare-import\<UTC>-<GUID>\` 维护暂存、按目标真实尺寸校验的保留备份与三态恢复日志，发布与回滚均持非共享写/删句柄核对 `FileIdentity` + SHA-256 后安全换出再非替换落位，发现并发外部修改时保留双方版本并返回 `recovery_required`。`WeaselDeployer/ImportDeployment.h/.cpp` 通过重叠 I/O 超时受检命名管道维护握手（先释锁再结束维护）、`installation_update`、`workspace_update` + `deploy_config_file` 校验，以及 `RimeLeversApi::restore_user_dict` 将校验锁定后的 `*.userdb.txt` 快照直接恢复合并进全新无 `.userdb` 目录（无需手工先打字），严格零云同步调用。
- **WebView2「数据导入」页与通用多标签外壳**：`WeaselDeployer/ImportPanel.h/.cpp`、`WeaselDeployer/import-panel.{html,css,js}`（`IDR_IMPORT_PANEL_{HTML,CSS,JS}` = `204–206`）接入 `settings.html` 的可扩展 `window.HareShell` 与 `U+001F` 严格白名单协议（会话不透明令牌、10 条/页明细分页、皮肤脏草稿阻断与协作取消）。

**测试与验收记录**：

- `tools\test-settings-import.bat`（x64 & Win32 Release `TestSettingsCore` + `TestUserDataImport` `[1]`–`[8]`）、`tools\test-skins.bat` 与 `tools\test-cloud-sync.bat full` 全部以精确退出码 `0` 通过。
- `TestUserDataImport` 含独立子进程真实 `librime 1.19.0` 集成测试（`backup_user_dict` 实测快照 + 合成 1.13.1 快照导入全新空目录 + 重复导入不翻倍词频 + 逐行 TSV 精确词频与元数据核验）、无网本地 `CloudSync` 5 项观察器正对照与零调用断言、Plum 延迟展开 9 项批处理测试，以及发布/回滚并发抢占、纯新增回滚重部署、管道超时与日志写入失败故障注入。
- 19 张多视口/暗色/150% DPI 与实机 WebView2 截图通过设计师视觉评审（`pass`），M1 + 阶段七全量变更通过独立代码审查（`approve`），`hare.dll`/`harex64.dll` 零新增非系统依赖。

## 阶段八：符号候选（完成）

在 Rime Lua 5.4 层以独立模块 `*hare.symbols` 实现搜狗风格的三类符号候选行为，不修改 `hare.dll`、渲染器或万象源码，兼容万象、朙月拼音、双拼等常见方案：

- **独立 Lua 组件与数据表**：`share/lua/hare/symbols.lua`（`P` 处理器与 `F` 滤镜，零万象或根 `rime.lua` 依赖）与 `share/lua/hare/symbols_data.lua`（0–20 序数 + 49 组联想符号与繁简/拼音别名，支持 `<HareUserDir>\lua\hare\symbols_data.lua` 用户覆盖并在损坏时单次告警透传）。普通态支持全拼与双拼/形码候选文本匹配，将主符号插在首页末位且不挤占第 1 候选（带原始候选缓冲上限与终端 `uniquifier` / `uniquifier@namespace` 兼容），使用非学习型 `hare_symbol` 候选不污染用户词库；按下可配展开键（默认 `F8`，可选 `F6`–`F9`）展开整组符号，支持翻页、选词、保留已确认前缀及 `Esc`/`Backspace`/复按展开键无损返回，展开期无关修饰组合键透传不失步。
- **构建暂存与安装打包**：`tools/stage-hare-data.bat` 将资产逐字节校验暂存至 `output\data\lua\hare\`（已接入 `build.bat`、`xbuild.bat` 并在 `.gitignore` 忽略生成目录）；`output/install.nsi` 强制打包并按所有权清理，升级恢复备份时检验目录与复制错误，失败保留 `$TEMP\hare-backup` 并中止安装。
- **按方案托管补丁与「插件与开关」初始页**：`WeaselDeployer/SymbolSettings.h/.cpp` 提供 Stage 9 兼容描述符 `hare.symbols`、管线与键位冲突检查、带 SHA-256 指纹与已部署键一致性校验的可逆 `<schema>.custom.yaml` 相对补丁、锁句柄换出非覆盖发布/回滚（首次启用失败完整恢复 `kAbsent`）、带环保护的传递依赖方案重部署与 `ImportMaintenanceGuard::Release()` 失败独立报告（`reload_failed`）。`WeaselDeployer/SymbolPanel.h/.cpp` 与 `plugins-panel.{html,css,js}`（`IDR_PLUGINS_PANEL_{HTML,CSS,JS}` = `207–209`）接入第四个标签页。

**测试与验收记录**：

- `tools\test-symbols.bat`（x64 & Win32 Release 真实 `librime 1.19.0` + Lua 5.4，全部 7 组独立子进程用例）、`tools\test-settings-import.bat`、`tools\test-skins.bat`、`tools\test-cloud-sync.bat full` 均以精确退出码 `0` 通过。
- `TestSymbolCandidates` 覆盖三类核心行为、已确认前缀保留（`你①`）、`page_size = 2` 与大量重复候选缓冲上限、展开期 `Ctrl+F8`/`Shift+F8` 透传、真实 `luna_pinyin` 与双拼禁用/启用对照、非学习型零词库污染（配 `你好` 阳性对照）、用户覆盖与损坏数据回退、三级传递继承启用/禁用/回滚、合法快捷键手工篡改指纹冲突、锁句柄换出并发竞态与 `symbols.*` 桥接/资源组装负例；6 张界面截图通过设计师评审（`pass`），全量代码通过独立审查（`approve`），`hare.dll`/`harex64.dll` 零新增依赖。
- 独立环境验收说明：真实万象完整方案包、固定版本 Rime Ice 与一次性沙箱 NSIS 升级/恢复演练按规格留作独立安装验收项。

## 阶段九：配置、插件与旧设置现代化面板（完成）

紫毫的全部日常图形配置统一收进六标签现代 WebView2 设置面板（`云同步 · 外观 · 方案与部署 · 插件与开关 · 通用设置 · 数据导入`），托盘与开始菜单主入口统一导向 `HareDeployer.exe /settings`，上游五对传统对话框源码（`SwitcherSettingsDialog`、`UIStyleSettingsDialog`、`FontSettingDialog`、`DictManagementDialog`、`UIStyleSettings`）完整保留可编译作为兼容与命令行后备，保持上游合并零冲突。

- **共享配置与部署事务基础设施**：`WeaselDeployer/SettingsResources.h/.cpp`（22 份 `RCDATA` 资源装配与 `1.5 MiB` UTF-16LE 硬上限校验）、`SettingsConfiguration.h/.cpp`、`CustomYamlPatch.h/.cpp`（基于 `libyaml` 精确源跨度的保注释修补，完整保留块级与流式序列行尾注释、单元素块序列与无关注释，遇未归属空行注释安全拒绝 `unsupported_yaml`）、`SettingsDeployment.h/.cpp`（64 KiB 分块流式 CNG SHA-256、锁句柄非共享换出发布/回滚、锁内目录与方案成员/业务依赖双重复验、发布后外部修改检测与目标级恢复锁定）及 `ConfigurationPanel.h/.cpp`（统一协议路由、每目标版本槽位淘汰保护、分页与跨页目标级失效协调）。
- **9.1 插件与开关**：`WeaselDeployer/PluginSettings.h/.cpp`、`PluginPanel.h/.cpp` 与 `plugin-catalog.{html,css,js}`（`IDR_PLUGIN_CATALOG_{HTML,CSS,JS}` = `210–212`）嵌入「插件与开关」页，与 Stage 8 `hare.symbols` 共存；实时枚举当前方案全部 `lua_processor`/`lua_filter`/`lua_translator`（含星号模块与子组件）及二元/多选 `switches`，经真库验证的原位索引置空（`engine/<pipeline>/@N: null`）实现精确可逆启停并与 Stage 8 任意顺序互操作；解耦开关与 Lua 列表分页渲染，跨目标失效完整保留未保存符号与插件草稿。
- **9.2 方案、部署与维护**：`WeaselDeployer/SwitcherSettings.h/.cpp`、`SchemasPanel.h/.cpp`、`ExternalRimeTools.h/.cpp`、`SettingsHandoff.h/.cpp` 与 `schemas-panel.{html,css,js}`（`IDR_SCHEMAS_PANEL_{HTML,CSS,JS}` = `213–215`），提供基于 `RimeLeversApi` 的方案发现/启用/排序/热键/每页候选数编辑、含未编译基础方案叠加与锁内漂移复验的 Stage 8 展开键冲突检测、零源文件写入的一键受检重新部署、释放排他互斥锁后的 `/dict` 词典管理弹窗交接，以及白名单外部 Rime 工具探测与目录证据说明；同步更新 `WeaselServer/WeaselServerApp.cpp`、`WeaselServer.rc` 与 `output/install.nsi` 本地化主入口。
- **9.3 统一外观**：`WeaselDeployer/FontCatalog.h/.cpp`、`AppearanceSettings.h/.cpp`、`AppearancePreview.h/.cpp`、`AppearancePanel.h/.cpp` 与 `appearance-panel.{html,css,js}`（`IDR_APPEARANCE_PANEL_{HTML,CSS,JS}` = `216–218`），整合纯色配色方案（亮/暗独立选择与回退）、DirectWrite 系统字体分页搜索与复合字体表达式保留、候选窗布局参数及内嵌的 Stage 6「图片皮肤」子视图；纯色外观与皮肤均经离屏 Direct2D `PreviewRenderer` / `SkinScene` 实时出图，避免 HTML 近似偏差。
- **9.4 描述驱动通用设置、搜索与高级编辑器**：`WeaselDeployer/SettingsDescriptors.h/.cpp`、`AdvancedSettings.h/.cpp`、`GeneralPanel.h/.cpp` 与 `general-panel.{html,css,js}`（`IDR_GENERAL_PANEL_{HTML,CSS,JS}` = `219–221`），内置 24 项可编辑描述符与 10 项专页跳转、支持有界 `hare-settings.yaml` v1 方案扩展（规范见 [HARE-SETTINGS.md](HARE-SETTINGS.md)，同步接入 Stage 7 本地数据导入）、确定性无正则跨页搜索（`繁`/`字号`/`候选`/`皮肤`/`符号`/`super_symbols`/`Shift` 精准直达），以及严格限定三目标的 3,072 字节 Base64URL 分片高级 YAML 编辑器（语法高亮、行号、IME 组合期防抖、`libyaml` 行/列校验、部署后标量与序列顺序递归回读、单目标 `reconcileTarget` 恢复解锁与跨方案草稿保护）。

**测试与验收记录**：

- `tools\test-stage9.bat`（x64 & Win32 Release `TestStage9Core` 全部 11 组用例 + 双架构 `HareDeployer`）、`tools\test-symbols.bat`、`tools\test-settings-import.bat`、`tools\test-skins.bat`、`tools\test-cloud-sync.bat full` 与 `tools\build-hare.bat` 均以精确退出码 `0` 通过；22 份嵌入式资源组装后 UTF-16LE 体积约 `0.93 MiB`（低于 `1.5 MiB` 硬上限）。
- `TestStage9Core` 在独立子进程实测 `librime 1.19.0` + Lua 5.4：验证原位索引置空可逆启停、真实方案排序与热键生效、3 组 WARP Direct2D 样式预览与部署后配置逐像素一致（`mismatched_pixels == 0`）、`hare-settings.yaml` v1 发现与边界拒绝、分片编辑器边界与序列回读，以及全部并发/恢复/跨方案草稿保护回归用例。
- 四个子阶段共 20 张多视口（680/920/1280）、暗色、150% DPI 及 6 标签实机 WebView2 截图全部通过设计师视觉评审（`pass`）；全量代码通过独立审查（`approve`）；`hare.dll`/`harex64.dll` 零新增非系统依赖，`HareServer.exe` 零 WebView2/miniz/编辑器依赖。

## 参考环境

开发者机器上的本机安装环境：

```
紫毫程序         D:\App\Rime\hare-0.18.0
紫毫用户目录     D:\App\Rime\HareUserData    （HKCU\Software\Rime\Hare\RimeUserDir）
```

用户目录中运行万象拼音 base 全拼方案（`v18.4.3`），配 RIME-LMDG 语法模型，默认英文标点。该目录从原小狼毫用户目录迁移而来（官方小狼毫已卸载）：方案、词典、`*.custom.yaml`、`custom_phrase.txt` 保持独立副本，`installation.yaml` 与 `build\` 由紫毫生成（设备标识独立），用户词库通过 `*.userdb.txt` 快照恢复合并而非复制 LevelDB 目录。

**Rime 默认只同步已经存在的用户词库**（`synchronizing 0 user dicts`）：新目录里 `*.userdb` 在未输入前尚未创建；设置面板的「数据导入」功能通过 `RimeLeversApi::restore_user_dict` 直接将校验后的 `*.userdb.txt` 快照恢复合并进全新目录，无需手工先打字。
