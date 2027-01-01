# LQJ 整合包格式

LQJ 使用 `.7z` 后缀和 LZMA2 压缩。作者在实例管理窗口选择要随包保留的内容，启动器把可单独取得的模组写入清单，并把实例的版本组件记录在 `game.txt`。请确认自己有权分发所选文件，并在分享前检查配置和存档中的个人信息。

## 目录结构

```text
示例包.7z
├── game.txt
├── name.txt
├── version.txt
├── mods.txt
└── data/
    ├── config/
    ├── resourcepacks/
    └── .lqj-patches/
        └── <小写 SHA256>.jar
```

文本使用 UTF-8。`data/` 下的路径相对于新实例目录，例如 `data/config/example.toml` 会安装到该实例的 `config/example.toml`。没有来源的模组可作为**随包模组**勾选后放入 `data/mods/`。作者应让一种文件只出现一次，避免清单与随包内容相互覆盖。

`data/.lqj-patches/` 是随包核心补丁的保留区，不是普通游戏目录：里面的文件只能是与 `game.txt` 中 `bundled:true` 补丁一一对应的 `<小写 SHA256>.jar`，导入时写入实例的组件缓存，不会复制到新实例的 `.minecraft` 目录。

## 导出与随包内容

在实例管理窗口的「版本」分区点「导出 LQJ 整合包…」生成整合包。导出列表按实例目录的实际层级展示为一棵先序树：目录行在前，随后是它的子项，可展开、折叠和搜索。

每个条目有三种状态：

| 状态 | 含义 |
| --- | --- |
| 随包 | 文件放入 `data/`，导入时直接复制，不需要联网；不写入 `mods.txt`。 |
| 仅写清单 | 只把来源与版本写入 `mods.txt`，导入时按来源下载；不放入 `data/`。只有模组可以选这个状态。 |
| 排除 | 既不放入 `data/`，也不写入 `mods.txt`。 |

普通文件、补丁与目录在界面上把「排除」显示为「不导出」。模组用行内的「状态」下拉框在三种状态间切换；普通文件和补丁行只有勾选（随包）与不勾选（排除）。目录用三态复选框：勾选表示整棵子树随包，半选表示部分子项随包，取消勾选后其中启用的 JAR 模组回到「仅写清单」、其他文件不导出；展开后可以逐项调整。

默认勾选与分类：

- 实例根目录下的 `config`、`defaultconfigs`、`kubejs`、`scripts`、`resourcepacks`、`shaderpacks` 及其子树默认随包；`saves` 默认不勾选。
- 只有 `mods/` 下（含嵌套目录）启用的 `.jar` 视作模组。`mods/` 下的 `.jar.disabled` 与其他文件是普通文件（OptiFine 二进制与原版核心的改名副本除外），默认不勾选，全选也不会自动打包它们；需要时可显式勾选随包。其他目录里的 `.disabled` 文件同样按普通文件处理，跟随所在目录的默认勾选与全选（例如 `config/` 下默认随包）。
- 未随包且未排除的模组必须有完整的来源 ID（平台、项目、版本）；否则导出会指出并拒绝。不需要的模组可切到「排除」，不必填来源。
- 随包的文件不会同时写入 `mods.txt`；仅写清单的模组不进入 `data/`。
- 受管组合 OptiFine 模组由版本组件管理，不会作为普通模组随包或写入 `mods.txt`。

一个导出树示例（`[…]` 表示当前状态）：

```text
补丁 example-patch.jar        [不导出]    勾选即确认可分发，随包放入 data/.lqj-patches/
▾ config/                     [随包]
    example.toml              [随包]
▸ saves/                      [不导出]
▾ mods/
    example.jar               [仅写清单]  平台、项目、版本 ID 齐全
    offline.jar               [随包]      写入 data/mods/offline.jar
    broken.jar.disabled       [不导出]
▾ resourcepacks/              [随包]
    pack.zip                  [随包]
```

导出会跳过或排除以下内容：

- 启动器内部与敏感内容：`.launcher/`、账号与凭据文件（如 `accounts.json`、`credentials.json`、`tokens.json`）、密码库目录、`logs/`、`crash-reports/`、任何 `*.log`、`*.part`、`*.part.meta`。
- 游戏本体共享位置：实例根目录的 `versions/`、`libraries/`、`assets/`、`natives/`、`servers.dat_old`。
- OptiFine 二进制：任何层级文件名含 `optifine` 的 JAR（如 `OptiFine_<版本>_<构建>.jar` 安装包、`OptiFine-<版本>_<构建>.jar` 受管模组），以及把同一文件改名成 `*.jar.disabled`、`optifine.disabled` 等的副本；受管组合 OptiFine 模组不会出现在树中。`config/optifine/`、`resourcepacks/<包>/optifine/` 等配置与资源目录、`OptiFabric` 等名称不含 `optifine` 的普通模组不算二进制，可正常随包。
- 符号链接与特殊文件不进入导出树；目录下存在这类条目时，不会把这个目录当作空目录整体带入。
- 空目录在目录本身被选中且不含未支持条目时单独随包写入；含子项的目录只写入选中的子项，未选中的兄弟不会被带入。

### 核心补丁与替换 JAR

实例的每个核心补丁（不论启用还是禁用）都会在导出列表顶部单独列出、默认不勾选。只有作者勾选确认有权分发时，该补丁才随包放入 `data/.lqj-patches/<小写 SHA256>.jar`，并把 `components=` 中对应条目的 `bundled` 写成 `true`；不勾选时只把 SHA256、纯文件名与启用状态写进 `components=`，其中启用项在导入时列为缺件、由玩家手动选择本地文件补齐，禁用项不要求本地文件。「全选」不会自动打包补丁。

以下内容不能随包：客户端替换 JAR，以及与已声明替换 JAR 内容相同、仅改了文件名的副本（在导出树里勾选它会在保存时被拒绝，导入时 `data/` 中这类文件也会被拒绝）；原游戏本体（共享的 `versions/`、`libraries/`、`assets/` 与根目录的 `natives/`、`servers.dat_old` 不进入导出树；`1.20.1.jar`、`client.jar` 等固定/版本名和当前实例版本对应的客户端/服务端 JAR，含改名成 `*.jar.disabled` 的副本，既不能作为随包补丁，也不会进入 `data/`）；OptiFine 安装包 JAR 或任何 OptiFine 二进制（含改名副本，同样不能作为随包补丁）；探针（文件名含 `probe` 的补丁不能作为随包补丁）；以及日志、凭据和启动器内部文件。替换 JAR 与 OptiFine 只把组件写入 `components=`，不计入 `data/`；OptiFine 安装包受版权限制，导入时也需要玩家自己从官网取得。

## 游戏组件

`game.txt` 每行记录一项。原版游戏将 `loader` 设为 `none`，加载器版本留空。带加载器时需要具体构建号。

```text
minecraft=1.20.1
loader=fabric
loaderVersion=0.16.10
```

### 版本组件声明

`game.txt` 还可选带一行 `components=`，记录实例的版本组件方案；旧包没有这一行时按原有四份文本的行为导入。导出时取值为单行紧凑 JSON 对象；导入接受合法的行内空白，并规范化为紧凑单行：

```text
minecraft=1.20.1
loader=fabric
loaderVersion=0.16.10
components={"schema":1,"lwjgl":"3.3.3","optiFine":"HD_U_I6","patches":[{"hash":"<64位小写 SHA256>","name":"example-patch.jar","enabled":true,"bundled":true},{"hash":"<64位小写 SHA256>","name":"local-patch.jar","enabled":true,"bundled":false}],"replacement":{"hash":"<64位小写 SHA256>","name":"client.jar","enabled":true}}
```

字段都可省略：

| 字段 | 含义 |
| --- | --- |
| `schema` | 声明格式版本；目前固定为 `1`。 |
| `lwjgl` | 要换用的 LWJGL 版本号（如 `3.3.3`）；省略表示跟随版本默认。 |
| `optiFine` | OptiFine 构建标识（如 `HD_U_I6`）；省略表示不使用。 |
| `patches` | 核心补丁数组，顺序即**核心覆盖顺序**，越靠后越优先。每项含 `hash`（补丁 JAR 的 SHA256）、`name`（纯 `.jar` 文件名）、`enabled`（默认 `true`）、`bundled`（默认 `false`）。 |
| `replacement` | 客户端替换 JAR，含 `hash`、`name`、`enabled`。不能写 `bundled`。 |

- 原 `minecraft`、`loader`、`loaderVersion` 仍取原字段；`components=` 不重复记录它们，也不记录 Java、加载器或 OptiFine 的本机路径。
- `name` 只用于显示，实际核对以 SHA256 为准；补丁或替换重名、重复哈希会被拒绝，补丁与替换 JAR 也不能共用同一 hash（替换 JAR 的字节不能借补丁重复分发）。
- 组件值只能是版本号或标识（`lwjgl`、`optiFine`）或纯文件名（`name`）：不接受 URL、绝对路径、命令或 Java 参数；未知字段一律拒绝。
- 随包补丁在 `data/.lqj-patches/<hash>.jar`，对应条目 `bundled` 必须为 `true`；未随包的补丁与替换只记 SHA256、纯文件名与启用状态。

### 核心覆盖顺序

启用核心替换时，以替换 JAR 作为合成基底；否则以基础 Minecraft 的客户端 JAR 为基底。启用的核心补丁按列表先后依次覆盖同名条目，后列出的补丁优先级更高，所以用「上移」「下移」调整顺序；启用状态为 `enabled:false` 的补丁与替换不参与合成。

- 只有启用的替换、没有启用的补丁时，直接使用替换 JAR 的原文件（字节不变）。
- 没有任何启用的替换或补丁时，直接使用共享的原版客户端 JAR。
- 其余情况由启动器在实例自己的缓存中生成合成后的客户端 JAR，再交给启动；共享的游戏版本与共享原版客户端 JAR 只读，不会被改写。
- 合成会去掉 `META-INF` 下的签名文件与过期的 `META-INF/INDEX.LIST`，保留 `MANIFEST.MF` 的主信息（如 `Main-Class`、`Launcher-Agent-Class`、`Multi-Release`）；后一个来源的主属性覆盖前一个。合并后的 JAR 不再带有原签名。

限制：Forge 1.13 及以上与 NeoForge 使用 `BootstrapLauncher`，它们从自己的库目录读取客户端，原版客户端 JAR 不在启动类路径中，核心补丁与核心替换不会生效。启动器和组件面板遇到这种搭配会说明原因并拒绝生效；可改用使用原版客户端 JAR 的加载器（如 Fabric、Quilt），或禁用/移除核心补丁与替换后再切换。

## 实例信息与整合包版本

`name.txt` 保存实例名、图标标识和作者描述。描述中的换行写成 `\n`，反斜杠写成 `\\`。

```text
name=山谷旅行
icon=applications-games
description=轻量生存包\n首次游玩请新建世界。
```

`version.txt` 只写整合包自身的版本号，例如 `1.2.0`。游戏版本与加载器版本单独保存在 `game.txt`。

## 模组来源

`mods.txt` 每行一个 JSON 对象。下例使用示意 ID，实际发布时要换成对应模组的真实 ID。

```jsonl
{"platform":"modrinth","projectId":"example1","versionId":"example2","path":"mods/example.jar"}
{"platform":"curseforge","projectId":"123456","versionId":"7890123","path":"mods/another.jar"}
```

`versionId` 对 Modrinth 是版本 ID，对 CurseForge 是文件 ID。`platform` 与 `alternatePlatform` 支持 `modrinth`、`curseforge`、`ftb`。可附加 `size` 和 `sha256`、`sha512` 或 `sha1` 供校验。`alternatePlatform`、`alternateProjectId`、`alternateVersionId` 可记录同一文件的另一来源。

## 导入与补齐

LQJ 导入通过「添加实例」的整合包入口进行，来源可以是本机 `.7z` 文件、文件夹或 HTTPS 直链。导入时先核对 `game.txt` 的版本与加载器：游戏本体与依赖库按当前下载源取得，模组与附件按 `mods.txt` 及 `alternate*` 记录的平台 ID 自动下载（清单记录不接受 `url` 等远程下载地址）。`data/` 中的随包文件复制到新实例的对应路径；预览里可取消勾选不需要的随包文件（如存档），未勾选的内容不会复制。

- **版本组件**：`components=` 中的加载器与 OptiFine 组合必须符合发布方依据，否则在写入任何实例文件前停止并说明原因。`lwjgl` 非空时，本机必须存在可换用的同代 LWJGL（按本机已安装的版本描述与文件核对）；无法满足时导入停止并说明缺少什么，不会退回错误的 LWJGL。独立 OptiFine 已有同版本、同构建且检查完整的版本目录时直接复用，否则用官方安装器安装；Forge/NeoForge 组合只接受发布方记载的精确组合，并把受管 OptiFine 模组放入新实例的 `mods/`。
- **随包补丁**：`data/.lqj-patches/` 里通过 SHA256 校验的补丁写入新实例的组件缓存。预览里取消勾选某个随包补丁等于禁用该补丁：保留哈希、名称与禁用状态，不参与覆盖，也不要求本地文件。
- **未随包的组件**：启用但未随包的补丁、启用但未随包的替换 JAR，以及 OptiFine 安装包，都会在预览中列为必须补齐的缺件，不能通过取消勾选跳过。点「补齐文件…」选择本地文件：补丁与替换按 `components=` 的 SHA256 核对；OptiFine 只接受与 `minecraft` 和 `optiFine` 构建匹配的官方安装包。不匹配的文件被拒绝；补齐前不会创建实例。禁用（`enabled:false`）的补丁或替换只保留哈希、名称与禁用状态，不要求本地文件。有效组件不会被悄悄跳过或当作普通文件复制。
- **旧包兼容**：没有 `components=` 的旧 LQJ 包按原有四份文本的行为导入。

- **缺件与手选**：密钥未配置、来源不可用、校验失败、上游不允许自动下载，或未随包的启用组件没有选择本地文件时，该项列为缺件，不会提交新实例。可在缺件列表手动选择本地文件补齐；已知大小与 `sha256`/`sha512`/`sha1` 仍会核对，不匹配的文件会被拒绝。补齐后再继续导入，已有实例与存档不受影响。
- **CurseForge 密钥**：默认留空；可在本机设置环境变量 `CURSEFORGE_API_KEY` 后启动，密钥只发往 `api.curseforge.com`，不会写入整合包或清单。未配置时 CurseForge 模组列为缺件，可手动选择本地文件。
- **下载源锁定**：下载源锁定为「仅 BMCLAPI」时，游戏本体与依赖库仍从 BMCLAPI 自动取得；启动器不会自动从 Modrinth、CurseForge 等平台下载模组或附件，也不会自动识别模组来源。此时可在缺件列表手动选择本地文件补齐，或在导出时手动填写来源 ID / 勾选随包保存；整包 HTTPS 直链不受此锁定影响。需要自动下载或自动识别时，把下载源切回自动或仅官方源。
- **识别**：导出窗口的「识别模组」按文件哈希查询 Modrinth/CurseForge（CurseForge 需要上述密钥）；查不到时不改动来源 ID，可手动填写或勾选随包保存。

请勿在清单里写入密钥、账号或本机绝对路径。
