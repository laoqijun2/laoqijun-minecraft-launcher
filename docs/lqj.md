# LQJ 整合包格式

LQJ 使用 `.7z` 后缀和 LZMA2 压缩。作者在实例管理窗口选择要随包保留的内容，启动器把可单独取得的模组写入清单。请确认自己有权分发所选文件，并在分享前检查配置和存档中的个人信息。

## 目录结构

```text
示例包.7z
├── game.txt
├── name.txt
├── version.txt
├── mods.txt
└── data/
    ├── config/
    └── resourcepacks/
```

文本使用 UTF-8。`data/` 下的路径相对于新实例目录，例如 `data/config/example.toml` 会安装到该实例的 `config/example.toml`。没有来源的本地模组可勾选后放入 `data/mods/`。作者应让一种文件只出现一次，避免清单与随包内容相互覆盖。

## 导出与随包内容

在实例管理窗口点「导出 LQJ…」生成整合包。`data/` 只包含勾选的实例文件与目录；存档（`saves/`）默认不勾选，日志（`logs/`、`crash-reports/`、`*.log`）以及启动器内部、账号与凭据文件不会随包：勾选普通目录时内部遇到这些名称会跳过，显式指定这些路径则直接拒绝。

`mods.txt` 始终写出：没有远程模组时是**零字节文件**，导入端按空清单处理。已识别来源的模组默认只写入 `mods.txt`，不复制进 `data/`；需要离线随包时请勾选放入 `data/`。未勾选且来源 ID 不完整的模组无法导出，需先识别或手动填写来源。

## 游戏组件

`game.txt` 每行记录一项。原版游戏将 `loader` 设为 `none`，加载器版本留空。带加载器时需要具体构建号。

```text
minecraft=1.20.1
loader=fabric
loaderVersion=0.16.10
```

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

LQJ 导入通过「添加实例」的整合包入口进行，来源可以是本机 `.7z` 文件、文件夹或 HTTPS 直链。导入时先核对 `game.txt` 的版本与加载器：游戏本体与依赖库按当前下载源取得，模组与附件按 `mods.txt` 及 `alternate*` 记录的平台 ID 自动下载（清单记录不接受 `url` 等远程下载地址）。`data/` 中的本地文件复制到新实例的对应路径；预览里可取消勾选不需要的本地文件（如存档），未勾选的内容不会复制。

- **缺件与手选**：密钥未配置、来源不可用、校验失败或上游不允许自动下载时，该文件列为缺件，不会提交新实例。可在缺件列表手动选择本地文件补齐；已知大小与 `sha256`/`sha512`/`sha1` 仍会核对，不匹配的文件会被拒绝。补齐后再继续导入，已有实例与存档不受影响。
- **CurseForge 密钥**：默认留空；可在本机设置环境变量 `CURSEFORGE_API_KEY` 后启动，密钥只发往 `api.curseforge.com`，不会写入整合包或清单。未配置时 CurseForge 模组列为缺件，可手动选择本地文件。
- **下载源锁定**：下载源锁定为「仅 BMCLAPI」时，游戏本体与依赖库仍从 BMCLAPI 自动取得；启动器不会自动从 Modrinth、CurseForge 等平台下载模组或附件，也不会自动识别模组来源。此时可在缺件列表手动选择本地文件补齐，或在导出时手动填写来源 ID / 勾选随包保存；整包 HTTPS 直链不受此锁定影响。需要自动下载或自动识别时，把下载源切回自动或仅官方源。
- **识别**：导出窗口的「识别模组」按文件哈希查询 Modrinth/CurseForge（CurseForge 需要上述密钥）；查不到时不改动来源 ID，可手动填写或勾选随包保存。

请勿在清单里写入密钥、账号或本机绝对路径。
