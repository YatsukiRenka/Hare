# 方案扩展设置描述（`hare-settings.yaml` v1）

紫毫（Hare）的「通用设置」页采用**描述驱动**渲染，除内置的 `weasel.yaml` / `default.yaml` 常用项与跨页跳转项外，还支持输入方案在包内随附声明式的 `hare-settings.yaml`（v1），把该方案特有的可调标量选项自动呈现为分组表单并纳入统一搜索，无需修改紫毫源码。

所有修改最终一律以保注释补丁写回 `<schema_id>.custom.yaml`，不改动方案原始文件。

## 文件位置与查找优先级

紫毫仅在经验证的紫毫用户目录与共享数据目录下按固定优先级查找（不做递归扫描，不接受任意外部路径，不联网）：

1. `<HareUserDir>\hare-settings\<schema_id>\hare-settings.yaml`
2. `<HareUserDir>\hare-settings.yaml`
3. `<HareSharedDir>\hare-settings\<schema_id>\hare-settings.yaml`
4. `<HareSharedDir>\hare-settings.yaml`

规则说明：

- **命名空间目录优先**：`<root>\hare-settings\<schema_id>\hare-settings.yaml` 适合同时安装多个独立方案包；根目录 `<root>\hare-settings.yaml` 适合单方案包便捷分发。
- **精确匹配 `schema_id`**：根目录文件的 `schema_id` 若属于其他方案会被静默忽略；若匹配当前方案但文件语法或校验失败，紫毫会展示可见诊断信息，**不会静默回退**到更低优先级的副本，且内置设置与其他页面保持可用。
- **本地数据导入兼容**：设置面板的「数据导入」页在扫描配置时自动识别上述两种布局，经完整 v1 校验通过后随配置一并迁入。

## 解析边界与安全约束

`hare-settings.yaml` 使用仓内 `libyaml 0.2.7` 在严格边界下解析，拒绝一切可能造成资源放大或语义歧义的 YAML 特性：

| 约束项 | 上限 / 要求 |
|---|---|
| 单文件体积 | `64 KiB`（65,536 字节） |
| 容器嵌套深度 | `8` |
| 全文档标量总数（含键名） | `256`（优先于单项数量上限） |
| YAML 文档数 | 仅允许 `1` 个文档 |
| `settings` 条目总数 | 最多 `32` 条 |
| 禁止语法 | 重复键、YAML 锚点（`&`）与别名（`*`）、显式标签（`!`）、合并键（`<<`）、控制字符（`< 0x20` 或 `0x7F`） |
| 路径文件类型 | 拒绝目录与重解析点（符号链接 / junction） |

## 文档结构（v1）

顶层必须为 YAML 映射，仅允许以下三个键（出现任何未知键即整份拒绝）：

| 顶层键 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `schema_version` | 整数 | 是 | 必须严格为 `1` |
| `schema_id` | 字符串 | 是 | 合法 Rime 方案 ID，须与当前选中方案精确一致 |
| `settings` | 序列 | 是 | 最多 `32` 条设置项描述 |

### `settings` 单条项字段

每条项必须为 YAML 映射，仅允许以下白名单字段（出现未知字段即拒绝）：

| 字段 | 类型 | 必填 | 约束 |
|---|---|---|---|
| `id` | 字符串 | 是 | 唯一 ASCII 标识（`[A-Za-z0-9_.-]`），最长 `64` 字符；宿主加载后会命名空间化为 `schema:<schema_id>:<id>` |
| `path` | 字符串 | 是 | 方案内安全配置路径（见下文），同一文件内不可重复 |
| `type` | 字符串 | 是 | 仅允许 `bool`、`int`、`enum`、`string` |
| `label` | 字符串 | 是 | 显示名称，1–64 个 Unicode 字符，无控制字符 |
| `help` | 字符串 | 否 | 简短说明，最多 `256` 个 Unicode 字符，无控制字符 |
| `group` | 字符串 | 否 | 表单分组名称，1–32 个 Unicode 字符；省略时默认归入「方案扩展」 |
| `keywords` | 序列 | 否 | 最多 `8` 个搜索别名，每条 1–32 个 Unicode 字符，无控制字符 |
| `min`、`max` | 整数 | `type: int` 必填 | 有符号 32 位整数闭区间，须满足 `min <= max` |
| `choices` | 序列 | `type: enum` 必填 | `2`–`16` 个不重复标量字符串，每条 1–64 个 Unicode 字符 |
| `max_length` | 整数 | `type: string` 必填 | `1`–`256` |

## 路径权限与范围限制

方案扩展描述只能声明并修改**当前方案自身**的普通标量键，不能越权影响其他方案或紫毫托管配置：

- **写入目标固定**：始终通过保注释补丁写入 `<schema_id>.custom.yaml`，不能指定其他目标文件或跨方案写入。
- **有效标量存在性校验**：`path` 在当前方案生效配置中必须已经存在且与声明的 `type` 兼容（`bool` / `int` / `string` / `enum`），否则拒绝加载。
- **路径格式规则**：由 `/` 分隔，最多 `8` 段，总长不超过 `160` 字节；不能以 `/` 开头或结尾，不能含空段、`.`、`..`、以 `__` 开头的 Rime 指令段，或 `@`、`+`、`=`、`:`、`\` 等特殊字符；每段仅允许 ASCII 字母、数字、`_`、`-`。
- **受保护根段禁止覆盖**：首段不得为以下紫毫或 Rime 核心托管段：
  - `engine`、`switches`、`schema`、`schema_list`、`patch`
  - `style`、`preset_color_schemes`
  - `hare_symbols`、`hare_stage9`
  - `cloud_sync`、`CloudSync`、`switcher`、`app_options`
- **纯文本与无原生预览**：v1 中所有扩展项固定 `previewable = false`（外观实时预览由紫毫内置描述符统一管理）；所有文本字段一律按纯文本渲染，不解析 HTML。

## 编写示例

### 示例一：放在 `hare-settings/<schema_id>/hare-settings.yaml`

```yaml
schema_version: 1
schema_id: example_pinyin
settings:
  - id: prediction_enabled
    path: prediction/enabled
    type: bool
    label: 开启联想
    help: 上屏后在候选窗继续显示关联词候选
    group: 输入辅助
    keywords: [预测, 联想, 接续]

  - id: prediction_limit
    path: prediction/max_candidates
    type: int
    min: 1
    max: 10
    label: 联想候选数量
    help: 单次最多展示的联想候选条数（1–10）
    group: 输入辅助
    keywords: [联想, 候选数]

  - id: hint_style
    path: tips/display_mode
    type: enum
    choices: [off, inline, comment]
    label: 提示展示方式
    help: 控制辅助提示在候选中的显示形式
    group: 显示偏好
    keywords: [提示, 注释]

  - id: user_prefix
    path: recognizer/custom_prefix
    type: string
    max_length: 16
    label: 自定义引导前缀
    help: 触发扩展功能的引导字符串（最多 16 字符）
    group: 高级选项
    keywords: [前缀, 触发键]
```

### 示例二：随单方案包放在 `<HareUserDir>\hare-settings.yaml`

只要将文件放在用户目录（或共享数据目录）根下并声明准确的 `schema_id`，当用户在设置面板选中对应方案时，紫毫会自动加载该文件中的配置项；选中其他方案时自动忽略。

## 排错检查清单

若编写的 `hare-settings.yaml` 未在「通用设置」页出现或提示 `descriptor_invalid`，按以下顺序核对：

1. 确认文件采用合法 UTF-8 编码、体积不超过 `64 KiB`、标量总数不超过 `256`，且不含 YAML 锚点/别名/合并键/重复键。
2. 确认顶层 `schema_version` 为整数 `1`，`schema_id` 与 `<schema_id>.schema.yaml` 的 ID 完全一致。
3. 确认每条 `path` 在该方案当前已部署配置中确实存在对应类型的标量，且首段未命中受保护根段。
4. 确认 `int` 同时提供有序的 `min`/`max`，`enum` 提供 `2`–`16` 个不重复 `choices`，`string` 提供 `1`–`256` 的 `max_length`。
