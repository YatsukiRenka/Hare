# 紫毫 / Hare

Windows 平台的 Rime 输入法，[小狼毫（rime/weasel）](https://github.com/rime/weasel)的分支，加了两样官方不做的东西：**图片皮肤**与**端到端加密的云同步**。

名字取自制笔的兽毛——小狼毫用狼毫，鼠须管用鼠须，紫毫即兔毫，白居易《紫毫笔》「尖如锥兮利如刀」。

## 现状

云同步、静态图片皮肤、独立默认用户目录与本地数据导入、符号候选，以及整合全部日常配置的六标签现代 WebView2 设置面板均已可用。

| 功能 | 状态 |
|---|---|
| 与官方小狼毫并存安装 | 可用 |
| 词频云同步，本地目录与 Cloudflare R2 | 可用 |
| WebDAV 与 Worker 后端 | 坚果云行为已实测并安全拒绝；新版 Worker 已部署并通过线上验证 |
| 端到端加密 | 可用 |
| 紫毫设置面板（云同步 / 外观 / 方案与部署 / 插件与开关 / 通用设置 / 数据导入） | 可用（防白屏启动、串行惰性 Rime 初始化与跨页草稿隔离） |
| 定时同步 | 可用 |
| 图片皮肤与皮肤面板 | 可用（整合于「外观」内，静态图、九宫格、立绘、`.ssf` 导入与实时 Direct2D 原生预览） |
| 独立用户目录与数据导入 | 可用（默认 `%APPDATA%\Hare`，支持方案/词典/皮肤/`hare-settings.yaml` 与 `*.userdb.txt` 快照安全迁移） |
| 符号候选（序号、箭头、符号键） | 可用（独立 `*hare.symbols` Lua 5.4 组件、0–20 序数 + 49 组联想符号、默认 `F8` 展开键与按方案托管开关） |
| 配置与插件现代化面板 | 可用（Lua 模块与方案开关、方案启用排序与一键部署、纯色配色与 DirectWrite 字体布局、描述驱动通用设置、`hare-settings.yaml` v1、跨页搜索与分片高级 YAML 编辑器） |
| 自动更新指向本项目 | 地址已改，签名与发布流水线未做 |

尚无发布版本。想用得自己编译，见 [docs/BUILD.md](docs/BUILD.md)。

## 云同步

Rime 自带把用户词库导出为快照、再合并其他机器快照的机制。紫毫不替换它，只在前后各接一段，把快照搬到云端：

```
拉取远端快照  →  Rime 自行合并  →  上传本机快照
```

词频合并是取较大使用次数，可交换且幂等，**不存在冲突**，因此没有冲突解决界面这种东西。

**四种后端，同时只启用一种：**

| 后端 | 要填的东西 |
|---|---|
| 本地目录 | 一个路径，配合任意网盘的同步文件夹 |
| S3 兼容存储 | endpoint、桶名、Access Key ID、Secret Access Key |
| WebDAV | 服务地址、用户名、应用密码 |
| Worker 代理 | Worker 网址、访问口令 |

S3 后端已在 Cloudflare R2 上验证；当前签名 region 固定为 R2 使用的 `auto`，MinIO、Backblaze B2 等其他 S3 兼容服务尚未完成兼容性验收。WebDAV 是否可用取决于服务是否真正执行条件创建：实测坚果云会忽略条件并覆盖，客户端会在正式密钥写入前安全拒绝。[`worker/`](worker/) 里的 Cloudflare Worker 是为了把配置从四项压到两项——它自己持有 R2 凭证，用户不必接触；新版 Worker 已部署并通过能力握手、条件创建、内容保持与数据密钥不变的线上验证。

后端、凭证、主密码、同步间隔都在设置面板里填。三个入口：托盘图标与语言栏按钮的右键菜单「紫毫设置」，开始菜单的「【紫毫】紫毫设置」，或 `HareDeployer.exe /settings`。**主密码没有命令行入口**——命令行对同机其他进程可见。

定时同步挂在常驻的 `HareServer` 上，默认每小时一次并在启动时同步一次；它每次到点都会重读设置，改了间隔不必重启。

**加密**。词库记录了用户输入过的每一个词，因此在离开本机前就已加密：

- 32 字节随机数据密钥（DEK）用 AES-256-GCM 加密快照
- 主密码经 Argon2id（m=64MB, t=3, p=1）派生密钥来包装 DEK，包装结果存在云端
- 新设备只需知道主密码；解开后 DEK 用 DPAPI 缓存本机，之后无人值守同步不再需要密码
- 设计上换密码只需重新包装 DEK，不必重加密历史数据；当前主密码轮换流程尚未实现

选内存硬的 Argon2id 而非 PBKDF2，是因为这里的攻击是**离线**的：拿到存储读权限的人可以把包装后的密钥取走慢慢爆破，无法限速也无法察觉。同等硬件下 Argon2id 每次猜测的代价比 PBKDF2 高两到三个数量级。

主密码要求最短 10 位，不强制字符类型组合——组合规则会把人推向可预测的替换写法，实测有效熵反而更低，这也是 NIST SP 800-63B 的现行建议。

## 图片皮肤

紫毫在候选窗既有的单窗口 Direct2D / DirectComposition 管线内支持静态图片皮肤，不引入额外叠加窗口：

- **皮肤目录与配置**：每个皮肤位于 `skins/<id>/`，包含 `skin.yaml`（v1）与静态图片（PNG、JPEG、BMP），支持九宫格拉伸背景、可溢出候选窗边界的立绘与可选暗色覆盖（未声明字段逐项继承亮色）；用户目录同名皮肤完全遮蔽共享目录。`weasel.custom.yaml` 中的 `style/skin` 指定当前皮肤，并支持逐色覆盖。
- **WebView2 外观与皮肤面板**：位于设置面板（`HareDeployer.exe /settings`）的「外观」页，与纯色配色方案、DirectWrite 字体及布局设置统一整合，提供缩略图墙、拖放或文件选择导入（支持独立图片与搜狗 `.ssf` 仅图片提取，不解析搜狗私有布局坐标）、九宫格原图切边检视、立绘拖拽与锚点定位，以及保注释写回 `weasel.custom.yaml` 并校验部署。
- **真实管线预览**：编辑器的实时预览由与候选窗共享同一套绘制流程的 Direct2D 离屏管线生成，保证调整出的切边与立绘位置与实际输入时一致。

当前版本支持静态图；动图与过渡动画留作后续扩展。

## 与官方小狼毫的关系

两者设计为可并存：TSF GUID、注册表路径、可执行文件名、安装目录、IPC 通道全部独立。

**配置文件名保持一致**（`weasel.yaml`、`weasel.custom.yaml`、`default.custom.yaml`），因此万象拼音、雾凇拼音这类现成配置直接可用；同时紫毫默认使用独立用户目录 `%APPDATA%\Hare`（已设 `HKCU\Software\Rime\Hare\RimeUserDir` 时保持原样），避免与官方小狼毫共用目录带来的两条硬代价：

- `installation.yaml` 只记得住一个发行版及其 librime 版本，两者版本不同，于是每次切换发行版，另一个启动时都判定配置变了并重建全部词典——重建期间没有可用词典，只能输入英文
- 用户词库是 LevelDB，开启时持排他锁，共用目录时同一时刻只能运行一个

可在设置面板的「数据导入」页从官方小狼毫或其他 Rime 目录安全迁移方案、词典、`*.custom.yaml`、OpenCC、皮肤与 `*.userdb.txt` 词库快照（带备份与失败回滚，绝不复制跨版本不兼容的 `*.userdb/` LevelDB 目录，也不触发云端上传）。

## 构建

```powershell
pwsh tools\install-deps.ps1       # 预编译 librime、Boost 源码、WebView2 SDK、共享数据
cmd  /c tools\build-boost.bat     # 编译 Boost 静态库
cmd  /c tools\build-hare.bat      # 构建，产物在 output\
cmd  /c tools\build-hare.bat installer   # 另外打 NSIS 安装包
cmd  /c tools\test-cloud-sync.bat # 双架构云同步核心测试与 Deployer 编译
cmd  /c tools\test-skins.bat            # 双架构皮肤核心与渲染测试
cmd  /c tools\test-settings-import.bat  # 双架构设置启动与本地数据导入（含真实 librime）测试
cmd  /c tools\test-symbols.bat          # 双架构符号候选（真实 librime Lua 5.4）与桥接测试
cmd  /c tools\test-stage9.bat           # 双架构配置、插件、外观像素一致性与通用设置/编辑器测试
```

需要 Visual Studio 的 C++ 桌面开发工作负载，含 ATL 与 MFC。**不要直接调用 `build.bat`**——它依赖包装脚本准备的环境。详情与几个环境陷阱见 [docs/BUILD.md](docs/BUILD.md)。

设置面板用 WebView2：SDK 只取头文件与静态加载器，产物旁边不多一个 DLL；运行时 Windows 11 自带，Windows 10 上缺失时面板会明说并退出。

## 文档

- [docs/CONTINUE.md](docs/CONTINUE.md) — 新机器上从克隆到跑起来的完整流程
- [docs/DESIGN.md](docs/DESIGN.md) — 设计决策与背后的取舍
- [docs/BUILD.md](docs/BUILD.md) — 工具链与环境陷阱
- [docs/HARE-SETTINGS.md](docs/HARE-SETTINGS.md) — 方案扩展设置描述（`hare-settings.yaml` v1）格式与编写指南
- [docs/ROADMAP.md](docs/ROADMAP.md) — 阶段划分与当前进度
- [docs/REVIEW-NOTES.md](docs/REVIEW-NOTES.md) — 审查结论，含判定不成立的条目与证据
- [CLAUDE.md](CLAUDE.md) — 给 AI 助手的项目约定

## 上游

本项目基于 rime/weasel，项目主页 https://rime.im 。其他平台的 Rime 发行版：Linux 用 ibus-rime 或 fcitx5-rime，macOS 用【鼠鬚管】，Android 用【同文】，iOS 用【仓】。

## 许可

紫毫新增的代码按 **AGPL-3.0-or-later** 授权，见 [LICENSE](LICENSE)。

由小狼毫衍生的部分仍受 **GPL-3.0** 约束，见 [LICENSE.txt](LICENSE.txt)。上游代码的许可不因分支而改变，紫毫也无权替它重新授权；GPL-3.0 第 13 条允许将 GPL-3.0 作品与 AGPL-3.0 作品组合分发，本项目正是这样的组合作品。

实际影响：分发二进制必须一并提供完整源码；**若把紫毫的同步服务端部署成网络服务供他人使用，服务端源码同样必须公开**——这正是选择 AGPL 而非 GPL 的原因。[`worker/`](worker/) 下的 Worker 属于此列。

第三方组件：

- [librime](https://github.com/rime/librime) — BSD-3-Clause
- [plum](https://github.com/rime/plum) — LGPL-3.0
- [Argon2 参考实现](https://github.com/P-H-C/phc-winner-argon2)（`third_party/argon2/`） — CC0 1.0 / Apache-2.0 双授权
- [libyaml](https://github.com/yaml/libyaml)（`third_party/libyaml/`） — MIT
- [miniz](https://github.com/richgel999/miniz)（`third_party/miniz/`） — MIT

上游其余依赖的许可见 [LICENSE.txt](LICENSE.txt)。

另见[致 Anthropic 的声明](ANTHROPIC.md)。该声明不改变现有许可条款。
