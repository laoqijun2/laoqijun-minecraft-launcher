# 13: 导入实验版 ZIP

**What to build:** 玩家选择一份官方清单之外的实验版 ZIP，在导入预览中确认游戏版本及缺少的资源，完成后可从首页独立启动。

**Blocked by:** 12

**Status:** ready-for-agent

**规格关联** 用户故事 7、9 · B01 · ADR 0001

- [x] 对可识别的实验版 ZIP 展示真实版本标识和待补内容，即使官方清单未列出该标识也能继续导入。
- [x] 对只提供版本描述的包，按其有效来源准备必要内容。已有合适运行环境和文件时复用它们，最终启动对应实验版。
- [x] 取消、压缩包损坏、内容越出目标范围或缺少必要信息时保持原件和其他实例完整，给出可处理的原因。
- [x] 通过统一入口验证有效和无效样例，核对导入范围、原件完整性以及最终启动的游戏版本。

## Comments

2026 年 12 月 22 日在 Linux AMD64、Qt 6.12.1 上实现并验证。官方实验版包（例如 `1_19_deep_dark_experimental_snapshot-1.zip`、`1_16_combat-6.zip`）实测只有一个版本描述文件（7.7 KB 压缩包 / 40.7 KB 描述），没有客户端与资源。工单按规格「清单外实验版走本地导入」完成：预览、按包内描述声明的有效来源准备内容、托管隔离目录、安全解包与失败回滚，并用官方包做了一次真实导入与真实启动（独立 Xvfb 上的标题界面截图）。

**应用接口**：`src/import.h` / `src/import.cpp` 增加第三类来源 `ImportKind::ZipArchive`。`ImportApp::preview()` 接受 `ImportPreviewOptions`（选定版本、复用来源、`ImportSetup` 取数/下载接缝）；`ImportPreview` 增加 `archivePath`、`managedRoot`、`reuseRoot`、`inheritedFrom`、`pending`、`canPrepare`、`downloadFiles/downloadBytes/reusableFiles`。`importSelected()` 对压缩包走 `importArchive`（压缩包没有可复制的存档/模组/配置）。`ImportDialog` 增加「选择压缩包」入口，显示真实版本标识、继承、托管目录、复用来源与「待补/准备」规模；有下载实现时提示「将按版本描述声明的地址准备 N 项」。首页 `Home::setImportSetup` 与 `main.cpp` 传入 `httpFetch()`/`httpDownloadFetch()`，界面与自动化测试共用同一条导入路径。

**识别与清单外标识**：只读 ZIP 中央目录与需要的那几个条目（新增 `listZip` / `readZipEntry` 于 `src/zip.*`，`extractZip` 行为不变），不整包解压、不写压缩包。识别 `<版本>/<版本>.json` 与 `versions/<版本>/<版本>.json` 两种官方布局；版本标识取自描述里的 `id` 而不是目录名——实测官方 1.19 深暗实验版包的目录是 `1_19_deep_dark_experimental_snapshot-1`，标识是 `1.19_deep_dark_experimental_snapshot-1`。导入不查询官方清单，清单外标识同样可以导入（测试用官方清单夹具确认该标识确实未列出）。

**按声明来源准备**：包内已有内容先写进启动器管理的隔离目录 `instances/.games/<标识>/`（`versions/`、`assets/`、`libraries/` 都在这里），其余文件复用安装模块的下载清单与下载引擎（`buildInstallPlan` + `installVersion`/`downloadFiles`，不另写下载器）：版本描述用包内原文（占位地址），资源索引优先包内或本地，缺失文件按描述里 `downloads.client`、`libraries[].downloads.artifact`、`assetIndex`、`logging.client.file` 声明的官方地址取回并校验 SHA1 与大小；已有游戏目录里校验通过的文件链接复用（复用是链接而非复制，测试核对 `isSymLink`）。再次导入同一版本时合并写入，不删除先前准备的文件；复用来源就是托管目录本身时不会重建自指链接。

**继承与早期原生库布局**：`inheritsFrom` 的补齐改用共享的 `mcmeta::resolveVersion`（工单 20 的接缝）：包内描述写进临时目录、父版本从复用来源链接后解析，与就绪检查和启动共用同一合并行为，导入结果是一份独立描述；父版本不在本机时在待处理项里说明限制。早期版本用 `libraries[].natives` + `downloads.classifiers` 声明原生库：**兼容转换**写在导入的描述预处理里——按包内描述补出独立的 `<名称>:<分类>` 条目，写入托管目录的描述因此能被启动与安装清单直接使用，压缩包不改写。真实材料第一次启动失败正是缺这一步（`Failed to locate library: liblwjgl.so`），补上后启动成功。该转换与工单 14/19 会在共同版本处理入口（`mcmeta` 的库路径/分层解析）收敛，当前实现只做描述层适配，未改 `launch`/`install` 的行为。

**安全解包与失败路径**：条目路径含 `..`、反斜杠、盘符、绝对路径或非规范路径，条目数、单条目大小、累计解压量超限，压缩包损坏或没有版本描述时拒绝整个压缩包并说明原因；描述缺少主类、标识不能用作目录名、继承无法解析时列成待处理项并阻止导入。取消（包内内容阶段）、校验失败或写入失败都会清理临时产物；本轮新建的托管目录在回滚时删除，压缩包与已有实例保持原样。准备阶段（下载）不支持中途取消：取消意图会在下载结束后回滚，不留下实例。

**测试证据**（`./scripts/check.sh` 全绿，已合入集成分支最新的工单 18/19：16 套件 305 项通过，另 `tst_importzip` 有 1 项真实材料用例在未提供材料时跳过）：
- 新增 `tests/importzip.pro` / `tst_importzip`（16 项，15 个用例）：只含描述的包展示真实标识与待补内容（含官方地址）、完整包导入后启动（假 Java 核对 `--version` 是实验版标识、类路径含包内客户端与复用依赖库）、旧布局/独立描述、声明继承父版本的补齐与缺父版本原因、损坏压缩包与越界路径被拒绝且不留文件、缺主类与坏描述被阻止、取消后无实例无托管目录、按声明地址准备（录制的取数/下载响应，核对客户端/依赖库/索引/资源对象/日志配置落盘与请求过的地址）、声明内容校验失败时失败且回滚、导入窗口的成功/待补/损坏路径、再次导入保留已准备文件。该套件为验证「最终启动的版本」链接 `launch`/`install`，其余用例不联网。
- `tst_zip` 11 项不变（新增的 `listZip`/`readZipEntry` 复用同一中央目录解析，解压行为与错误文案不变）。
- 合并后的全套件实测：readiness 32、gameruntime 21、catalog 11、launch 16、download 29、java 20、install 25、zip 11、accounts 8、auth 24、window 13、instances 14、import 13、importzip 16（+1 跳过）、layers 6、home 46。导入相关的两个测试工程按合并后的安装模块补链 `gameruntime.cpp`（工单 19 让安装清单接收 `RuntimeEnvironment`）。

**真实材料证据**（产物只在 `build/real-test/`，已 gitignore，仓库不含 Mojang 文件）：
- 官方包：`launcher.mojang.com/v1/objects/b1e589c1d6ed73519797214bc796e53f5429ac46/1_19_deep_dark_experimental_snapshot-1.zip`（7,717 B，仅描述 40,683 B）与 `launcher.mojang.com/experiments/combat/…/1_16_combat-6.zip`（7,048 B）。
- 预览（复用本机 1.20.1 游戏目录）：识别 `1.19_deep_dark_experimental_snapshot-1`，10 项可复用、待补 34 项（客户端 19.4 MB、依赖库、资源索引、日志配置），每项给出描述声明的官方地址；确认官方清单未列出该标识仍可导入。
- 完全按声明地址准备（无复用来源、真实网络）：需准备 1,325 项 / 342,812,610 B，续传复用 1,910 项；托管目录最终约 500 MB（客户端 20.3 MB + 44 个依赖库/原生库 jar + 3,190 个资源对象 + 资源索引 365,517 B + 日志配置 888 B）。导入后真实启动：9.5 s 内取得「运行中」，`--version` 为实验版标识。
- 隔离桌面复跑（独立 Xvfb :94，1280×800，Mesa llvmpipe，未占用用户桌面）：导入 → 启动 → 保持运行 100 s，截图 `build/real-test/experimental/evidence-title-65.png` 显示标题界面（Singleplayer / Multiplayer / Minecraft Realms / Options / Quit Game），左下版本字样为 **Minecraft Deep Dark Experimental Snapshot 1**；日志含 `Setting user: Steve` 与离线身份下的 `Failed to verify authentication`（与工单 05 的实机记录一致，属预期）。首次尝试（未做旧 `natives` 布局适配）失败于 `Failed to locate library: liblwjgl.so`，如实记录。
- 1.16 战斗测试包（`1_16_combat-6.zip`）用同一流程预览识别为 `1_16_combat-6`；其依赖库与资源不在本机，待补内容按声明地址列出。

**未完成与限制**：
- 只验证了 Linux AMD64 上的真实导入与启动；Windows/macOS 与 ARM64 未验证。链接复用依赖符号链接：无法创建链接的平台会说明原因并把内容留在待补列表。
- 父版本只在本机已有的游戏目录里找；父版本缺失时明确列为待处理项，不凭清单凭空下载父版本。
- 打包内容里没有「只声明继承、完全无客户端」以外的其它遗留布局（如 `minecraftArguments` 旧字段）的真实样例，未实机覆盖。
- 下载阶段不可中断：取消在下载结束后回滚；如需真正的下载中断恢复，应接入工单 10 的续传/取消语义。
- 六平台实机与「界面可交互」只在 Xvfb 标题界面层面验证过一次；点击进入单人世界等更深交互未验证。
