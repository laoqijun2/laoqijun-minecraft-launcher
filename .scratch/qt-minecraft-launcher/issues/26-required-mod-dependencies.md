# 26: 自动补齐前置库

**What to build:** 玩家向实例添加或导入模组时，在安装清单中看到该模组需要哪些前置库。对确定的依赖自动补齐，对无法确认的依赖解释缺项。

**Blocked by:** 20

**Status:** ready-for-agent

**规格关联** 用户故事 17、18 · B04

- [x] 用依赖 Fabric API 的模组验证清单分别列出 Fabric Loader、模组和兼容的必要前置库，能区分已满足项与待下载项。
- [x] 玩家确认后自动取得缺少的兼容依赖。多个模组需要同一兼容前置库时只补齐一次，进入游戏后核对依赖已满足。
- [x] 对声明不完整、版本要求互相冲突或无法确定来源的项目，指出相关模组与待处理项，不猜测版本或覆盖现有文件。
- [x] 通过统一入口重放缺少、已有、重复及冲突依赖，核对安装结果和受保护的原件。依赖规则按实际声明应用到有足够依据的模组组合。

## Comments

### 实现（2026-12-22，ticket-26）

- 分支 `ticket-26`，基于 `spec/qt-launcher`，已合入 `d6e50dd`（统一 ZIP：`listZip` 含 META-INF、`readZipEntry` 带 `*found`、`listZipEntries` 薄适配）与 `60961e5`（锁定来源、`DownloadResume/DownloadResponse`）。模组元数据读取直接使用统一 ZIP 接口，没有保留额外的 ZIP 解析器。
- 应用接口在 `src/moddeps.h` / `src/moddeps.cpp`：`ModDependencyApp::preview/confirm` 由 Qt 窗口 `ModDependencyDialog`（`src/moddialog.*`）与 `launcher-cli` 共用。只读所选 JAR 根部 `fabric.mod.json`；按 Fabric Loader 的版本谓词比较 `depends`（`*`、精确版本、`>`/`>=`/`<`/`<=`、`~`、`^`、`x` 通配符、空格 AND、数组 OR、构建元数据忽略；非法约束列为声明不完整）。清单分别列出 Fabric Loader、Minecraft、Java、所选模组、Fabric API（`api` 角色）与其他前置库，区分已满足、待下载、待核实、无法确认来源、冲突、不兼容、声明不完整与受下载源限制。
- **预览不下载 JAR**：`resolveFabricApi` 只查询 Modrinth 官方版本元数据（`game_versions`/`loaders`/文件名/大小/SHA1）并按所选模组约束选最新兼容候选；本地存在完整且 SHA1/大小匹配的已验证缓存时读取其 `fabric.mod.json` 与内嵌模块作为明确依据；未缓存时列出待下载的确切候选/大小/SHA1，并在条目、说明与摘要中标注「未下载 JAR、JAR 声明待安装前核对」。不会为核对而下载一个或多个候选版本。
- **确认取得同一候选并核对后才发布**：确认只获取预览选定的待下载候选（每项一个），在写入实例前核对 SHA1/大小、包身份与版本、内部 `fabricloader`/`java`/`minecraft` 声明、内嵌模块、候选自身的非环境必要依赖、候选与已有/所选模组的双向 `breaks`/`conflicts`，以及所有「待核实」依赖；全部通过才进入暂存目录校验并逐个改名写入。发现坏声明时说明原因、保留原有文件、撤销本次新增缓存（含 `.part`/`.validator`），不写所选模组或候选 JAR。正常路径仅获取选中的一个候选；错误后不回头下载其他版本。
- **已知来源与无明确依据的依赖**：只接入 Modrinth 官方 Fabric API 项目 `fabric-api`（`P7dR8mSH`）；下载地址只接受 `cdn.modrinth.com` 上该项目版本文件。`fabric` 旧别名与 `fabric-api` 合并为一个前置库。Fabric API 已安装或本地已验证缓存时可按实际内嵌模块解析子模块；预览只计划下载而尚未核对时，与待下载 Fabric API 同时声明的未知依赖保守列为「待核实」（非阻塞、不冒充已满足），确认读取候选 JAR 后未提供则拒绝写入。其余未知前置库列为无法确认来源，不猜测版本、不自动下载。
- **已满足/冲突与保护**：已有满足约束的模组/前置库时不访问网络；已有版本不满足、同名文件内容不同、多个已存在模组提供同一依赖、所选模组同 id 多版本、`breaks` 命中时列出冲突并阻塞确认；不覆盖、不删除任何已有文件。
- **下载源与续传**：使用与其他安装相同的 `DownloadSourcePolicy`（首页下载源/CLI `--source`+`--lock-source`）。自动模式与仅官方源允许从 Modrinth 官方 CDN 取得 Fabric API；锁定仅 BMCLAPI 时不请求 Modrinth，列为「受下载源限制」并说明恢复方式；实例 mods 目录里已验证的 JAR 仍可作为本地补件复用。确认阶段的中断下载把前缀与 ETag/Last-Modified 存入 `.part`，经 `DownloadResume` 从断点续传，通过 SHA1/大小核对后才发布到缓存/实例。
- 界面：首页实例行新增「添加模组」按钮打开 `ModDependencyDialog`；显示所选模组表与组件/前置库表、安装清单与「待核实」摘要，有阻塞项时禁用确认；取消不写文件。`main.cpp` 注入真实 Modrinth 取数/下载与默认下载源策略，`Home::addModsToInstance` 用首页当前下载源策略。

### 测试与证据

- `tst_moddeps` 25 项（`tests/moddeps.pro`，`-j1`）：版本谓词/非法约束；真实 AppleSkin 与 Fabric API 元数据及缺声明/坏 JSON/schema/类型/仅 quilt 元数据拒绝；清单区分与已满足/待下载/待核实/未知/冲突/不兼容/不完整/受锁定；缺少→确认→已有重放；重复依赖一次下载；旧版 API 冲突不覆盖；多提供者冲突；未知来源不猜；声明不完整阻塞；环境约束；重复选择与同 id 多版本；同名不同内容保护；下载失败/哈希不符不写文件；Modrinth 失败；Fabric API 内嵌模块与 `breaks`；锁定 BMCLAPI 不请求 Modrinth 且已有本地文件可复用；中断下载 `.part`+validator 续传后发布。新增/修订的验收用例：
  - `previewNeverDownloadsJarsAndConfirmFetchesOnlyTheSelectedCandidate`：注入 `DownloadFetch` 断言预览 `downloadRequests == 0`、缓存目录不存在、待下载项 `verifyAtConfirm` 且说明含「未下载 JAR」「全部通过才写入实例」；确认 `downloadRequests == 1` 并写入 2 文件。
  - `confirmRejectsBadCandidateDeclarationIdentityAndConflicts`：错误包身份 / 内部加载器声明不符（`>=0.99.0`）/ 缺少必要依赖 / `breaks` 命中 AppleSkin 四类坏候选——预览因只读元数据不阻塞；确认只取一个候选后失败，`keep-existing.jar` 字节不变，未写所选模组或候选 JAR，坏缓存被撤销。
  - `unverifiedSubmoduleWithoutCandidateEvidenceBlocksConfirm`：同时声明 `fabric-api` 与 `fabric-api-base` 时预览列为「待核实」且非阻塞；确认候选未内嵌该模块则拒绝写入并保留原件。
  - `previewReadsVerifiedLocalCacheAndResolvesSubmoduleWithoutDownload`：本地已验证缓存（含内嵌模块）时预览直接按实际 JAR 解析子模块，确认 0 下载。
- `tst_home` 全量 57 项通过（新增 2 项）：首页「添加模组」→ 真实模态窗口预览/确认 AppleSkin+Fabric API（来源游戏目录不变，确认下载一次）；预置冲突文件时确认禁用、取消后原件不变。`tst_zip` 11 项通过；构建应用与 CLI 成功。
- 真实重放（最终 `launcher-cli`，只读复用父工作树 `ticket-20` 的 1.20.1+Fabric Loader 0.20.1 与 `real-test` Java 17.0.21.1，产物只在忽略的 `build/ticket26-real/`）：
  - 缺少（空缓存 `cache-v2`、空实例 `instance-v2`，AppleSkin + 自造演示模组）：**仅预览**后 `cache-v2/moddeps/files` 与 `instance-v2` 都不存在，输出「待安装前核对：1 项」与「候选 0.92.13+1.20.1 的 JAR 声明……未在预览中下载核对」；加 `--mods-confirm` 后只缓存 1 个 Jar（`075a98…`，2,137,259 B），新增 3 文件、下载前置库 1 个，并输出「已核对候选 JAR 的包身份、fabricloader/java/minecraft 声明、内嵌模块与关联不兼容声明：Fabric API 0.92.13+1.20.1」。
  - 已有/重复重放：新增 0、复用 3、0 下载。
  - 冲突：已装真实 0.92.12 且模组要求精确 0.92.13 → 冲突阻塞；旧文件 SHA1 `3e9cdd…` 前后不变。
  - 未知来源、无 `fabric.mod.json`、同时存在 0.92.12+0.92.13（歧义）均阻塞且不写文件。
  - `--source bmclapi --lock-source`：受下载源限制，不请求 Modrinth，实例目录未创建。
  - 确认发现坏声明：真实发布包声明正确，无法从真实来源制造坏包；由 `tst_moddeps` 注入坏候选 JAR 覆盖（见上）。
- 真实界面：`ModDependencyDialog` 用真实 `httpFetch/httpDownloadFetch` 在 offscreen 平台渲染并截图：`docs/evidence/26-mod-dialog-preview.png` 为真实官方元数据 + 空缓存（预览不下载、摘要含「确认后核对 1 项候选 JAR 声明/待核实依赖」）；`docs/evidence/26-mod-dialog-installed.png` 为确认后状态（该次复截因本机到 Modrinth CDN 的 IPv4 路径缓慢改读本地已验证缓存，状态显示「已完成：新增 2 个文件，下载前置库 1 个」）。真实网络下载/核对/写入由 CLI 确认与 `tst_home` 覆盖。
- 真实启动（Xvfb :88，工单 17 的 Xvfb 二进制，Mesa/llvmpipe）：`instance-v2` 中 AppleSkin 2.5.2+mc1.20.1、Fabric API 0.92.13+1.20.1（含 53 个内嵌模块）、自造 `ticket26-demo-mod 1.0.0`；`[38.0] 运行中`，PID 18，65 秒后停止（143）；日志 `Loading Minecraft 1.20.1 with Fabric Loader 0.20.1`、`Loading 62 mods:` 列出 `appleskin`、`fabric-api` 与内嵌模块、`ticket26-demo-mod`，`Setting user: Steve`，`Reloading ResourceManager: vanilla, fabric (appleskin, cloth-config, fabric-api, ...)`；点击引导 Continue 后进入主菜单，截图 `docs/evidence/minecraft-1-20-1-fabric-api-mods-main-menu.png`（splash「Yay, you did it!」）。
- 完整记录见 [docs/evidence/26-mod-dependencies.md](../../../docs/evidence/26-mod-dependencies.md)。

### 未验证与限制

- 只实测 Linux AMD64 + Minecraft 1.20.1 + Fabric Loader 0.20.1 + Java 17.0.21.1；其他平台/版本与 Quilt/Forge/NeoForge/LiteLoader 实例未验证。
- 已知来源只接入 Modrinth Fabric API；未接入 CurseForge。预览不下载候选 JAR，包身份/内部声明/内嵌模块在确认阶段核对；仅依赖 Fabric API 子模块 id（未直接声明 `fabric-api`/`fabric`）的模组不会自动映射到来源；不处理模组间传递前置库；不自动更换 Fabric Loader/Java；不覆盖或删除旧模组，更新需手动移除旧文件。
- 本会话沙箱中 Qt xcb 平台连接 Xvfb 挂起，真实桌面/Xvfb 上的 Qt 对话框截图未取得；对话框截图由同一真实控件在 offscreen 平台渲染并走真实网络，首页流程由 `tst_home` 真实控件覆盖。真实 Xvfb 用于游戏启动验证。复截确认后截图时 IPv4 到 `cdn.modrinth.com` 很慢（IPv6/curl 正常），该次改读本地已验证缓存；真实网络确认流程由 CLI 覆盖。
- 锁定仅 BMCLAPI 时只支持复用实例 mods 目录已有的有效 JAR，未提供独立的本地补件选择器；真实网络下载中途杀进程后的跨进程续传未实测（由确定性响应覆盖）。
- 未在本分支重跑 `scripts/check.sh` 全部套件；合入的 Forge/OptiFine/实验版导入等套件由集成基线验证。
- 分支提交：`aa58ea7` 实现、`9cc5310` 界面布局与真实截图、`734e1b5` 合入统一 ZIP、`72dcfc8` 合入锁定来源/续传、`55af888` 文档与来源策略接线、`5840b35` 工单收尾；`a58aace` 预览不下载 JAR、确认核对候选后发布（验收第 12 条修订）；本工单收尾提交为其后的 `chore(ticket-26)` 提交。
