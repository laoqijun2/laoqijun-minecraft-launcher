# 关闭修复、下载提速与 QML 全量重写

**状态：已完成（2026-12-26）**——分支 `integration/qml-rewrite`，代码与测试收口提交 `2083cbc`；工单 01–09 见 `.scratch/qml-rewrite/issues/`，实测结果、未达标项与偏差见文末「实测结果与偏差」与 `docs/evidence/qml-rewrite-validation.md` §5。低占用为部分达成（低占用模式达成，硬件 RSS 与二进制未达）；交叉编译、真实全量安装、HMCL 对比等未做项如实保留。

**What to build:** 解决玩家反馈的三件事——①启动器关不掉（窗口消失但进程残留）；②下载慢（同机同网络明显慢于 HMCL）；③版本下载的资源分类不直观——同时按 HMCL 的版本分类与下载交互、当前 KDE 桌面主题，用 QML/Kirigami 重写全部界面（删除 Widgets 界面层），并以低占用为目标完成验证与文档收口。

## 已定决策（2026-12-25 grill，第一轮弹窗）

1. **关闭**：玩家点关闭后弹窗确认；确认后启动器退出，不再出现「窗口消失但进程还在」。
2. **下载**：慢在资源对象（大量小文件）与游戏文件（客户端+依赖库）；同机同网络 HMCL 明显更快；下载源为自动（未改过）。
3. **分类**：四层都要改——游戏版本分类、安装清单组件分类、整个下载页信息架构、模组/整合包/资源包/光影包等下载入口。
4. **参照 HMCL**：版本按类型分区（含愚人节版本单独成类）；搜索 + 版本行显示类型与发布日期；自动安装（推荐版本 + 加载器一键装）；手动安装（分类浏览后选加载器）；保留安装前清单确认（必需/可选/已可复用）、锁定下载源与预计下载量。只参考交互，不复制 HMCL 代码。
5. **全量 QML**：全部界面 QML，删除 Widgets 界面层与「经典首页」；写新 ADR 取代 ADR-0004；保留 qmake、C++ 核心与 QtTest。
6. **主题**：统一 Kirigami，跟随当前 KDE 桌面（配色、Breeze 图标、系统字体、明暗切换）。
7. **低占用**：同时盯空闲 RSS、冷启动首帧、空闲 CPU/GPU、安装包体积/依赖数量。
8. **渲染**：保持 Qt Quick 默认硬件渲染，关闭非必要动画。
9. **顺序**：先修关闭与下载，再分批 QML 重写。

### 第二轮待确认项（两次弹窗超时，以下按推荐默认值执行，可在审阅时调整）

10. **关闭确认时机**：每次点关闭都弹确认（用户原话「点击关闭后弹窗确认」优先于「仅忙碌时」）；弹窗随在途任务与游戏状态显示不同说明。设置中提供「关闭时确认」开关，默认开。
11. **确认后任务处理**：取消在途登录/下载/安装/元数据请求并立即退出；下载保留 `.part` 与 `.part.meta` 断点；点「取消」则继续运行。
12. **游戏运行中关闭**：游戏继续运行（`GameLauncher::detach()`），启动器退出，不结束游戏。
13. **下载改造深度**：保留断点续传、校验、源锁定、代理语义，重写并发调度与连接管理（复用连接、按慢换源与分片换源、动态分块、元数据并行、in-flight 进度）。
14. **并发取舍**：默认较高并发（文件 8–12、单文件分块 4–6 路、全局在途连接预算约 32），设置里可切换低占用档；不默认限速。
15. **模组等入口范围**：本次只实现游戏版本 + 加载器 + Java 的下载与安装；下载页为模组/整合包/资源包/光影包预留入口与占位说明，功能另开工单。
16. **主导航**：常驻导航「首页（实例与启动）/ 下载 / 实例 / 模组 / 账号 / 设置」；导入为首页/实例页内对话框；诊断（检查详情、脱敏诊断文本与复制）在首页内展示；首次运行引导保持独立全屏向导。
17. **版本分类细则**：愚人节版本单独分区；远古版本合并为「远古版本」一区（行内标 Alpha/Beta）；快照区含预发布与候选（行内分别标「预发布」「候选」）。
18. **版本列表默认视图**：默认只展开「正式版」，快照/远古/愚人节折叠并显示数量；搜索覆盖全部类型并自动展开命中的分区。
19. **低占用目标**：先量当前基线再定数字，验收对比基线（见「验证」）。
20. **批次**：批 1＝版本下载/安装 + 关闭与下载修复；批 2＝首页/实例/启动/导入（含诊断展示）；批 3＝模组/设置/账号/引导；批 3 收尾时删除 Widgets 界面层。

## 已查明的事实（只读调查，2026-12-25）

### 关不掉

- 双顶层窗口：QML `Kirigami.ApplicationWindow` 是主窗口；Widgets `Home` 同时存在（隐藏）且可经「打开经典界面」显示（`qml/HomePage.qml:186-193` → `src/homecontroller.cpp:117-119` → `src/main.cpp:278-282`）。`Home` 未覆写 `closeEvent`，点 X 只隐藏；另一窗口仍在时不触发 `lastWindowClosed`，进程残留。
- `WindowPolicy` 的 Hide/Restore/Quit 只作用于 `Home`（`src/main.cpp:216-233`），不作用于 QML 窗口；隐藏后恢复模式下游戏结束会把经典 Home 重新显示在 QML 窗口之上。
- 退出不取消在途任务：引导微软登录在全局 `QThreadPool` 上阻塞（loopback 等待 300 s、设备码轮询最长约 900 s；`src/main.cpp:258-260`、`src/authfetch.cpp:19`、`src/auth.cpp:596-636`）；`QThreadPool` 全局实例析构无超时等待。下载/安装不可取消（`src/download.cpp:313,376` 等 `waitForDone()` 无超时；`src/downloadfetch.cpp` 无中止接缝）；`CatalogDialog` 无取消入口。
- QML 窗口点 X 走默认 `quitOnLastWindowClosed`：无确认、不取消任务。

### 下载慢

- 每个请求新建 `QNetworkAccessManager` 并随响应销毁（`src/downloadfetch.cpp:126-127`），TCP/TLS 不能复用；小文件与资源对象（上千个）受 6 个 worker 逐个建连限制。
- 换源只在出错（超时/5xx/429/校验失败）后触发，不按「慢」换源；首选源探测只比版本清单前 64 KB，选错后每个文件先重试 4 次（`src/download.cpp:589-600`）。
- 分块只覆盖 ≥8 MB、有校验值、仅首选源的文件（`src/download.cpp:562-563`），固定 3 路（`src/download.h:258-260`）；任一分块失败即清空区间、整文件降级为单连接重下（`src/download.cpp:333-345,378-382`）。
- 元数据并行预取 `downloadMetadataBatch` 已实现但生产调用均为单项（`src/install.cpp:78-88`、`src/catalog.cpp:36-46`、`src/java.cpp:152-162`）；安装阶段元数据 → 游戏文件 → Java → 加载器严格串行（`src/install.cpp:788,940-948,1000-1014,1044`）。
- 进度只在整文件完成时累加，流式下载期间进度不跳（`src/download.cpp:1507`）；UI 每 250 ms 轮询（`src/catalogdialog.cpp:292,1442`）。
- 复用判定对每个已存在文件全量算 SHA1+MD5（`src/download.cpp:1417-1432`）。

### 版本分类与下载界面

- 版本列表为 `QTreeWidget` 两列平铺（`src/catalogdialog.cpp:199-204,428-443`），唯一筛选是类型下拉（全部/正式版/快照/远古 Alpha/远古 Beta），无搜索、无分区、无愚人节分类；行内只有版本号与类型标签。
- 分类标签：正式版、快照、快照·预发布（`-preN`）、快照·候选（`-rcN`）、远古 Alpha、远古 Beta（`src/catalogdialog.cpp:465-477`）。
- 加载器为选中版本后的独立下拉（原版 + 各族构建，Forge/NeoForge 最多 200 条、其余 25 条），OptiFine 另一下拉（`src/catalogdialog.cpp:298-348,587-623`）。
- 安装清单固定五类：客户端、依赖库（含原生库）、资源索引、资源对象、日志配置（`src/catalog.cpp:213,239,265-266,362`），另按选择追加加载器/依赖库/描述、Java 运行时、OptiFine 安装包；每类只显示条目数、大小、可复用数/未知数（`src/catalogdialog.cpp:41-64`）。
- 没有「必需/可选」分组：计划内文件全部必装；「可选」仅是装前对加载器与 OptiFine 的选择；也没有逐文件清单；安装中才显示阶段、文件数、来源统计。
- 无整合包/资源包/光影包下载；只有 Fabric API 等模组前置库查询（`src/moddeps.cpp`）。
- 官方清单版本类型：release 105、snapshot 770、old_alpha 35、old_beta 26（2026-12-25 取数，共 936）。按发布日期与已知愚人节名单核对，清单中愚人节版本候选为：`15w14a`、`1.RV-Pre1`、`3D Shareware v1.34`、`20w14infinite`、`22w13oneblockatatime`、`23w13a_or_b`、`24w14potato`、`25w14craftmine`、`26w14a`（2026-04-01，待人工复核；24w14a 为 04-03 的普通快照，不算）。

### UI 现状

- QML/Kirigami 仅 9 个文件 1035 行：`qml/Main.qml`、`HomePage.qml`、`OnboardingWizard.qml`、`qml/pages/{Java,Appearance,Download,Login,Finish}Page.qml`；默认进入 QML，失败回落 Widgets Home。
- Widgets 界面约 6.8k 行：`Home`（`src/home.cpp` 2177 + `home.h` 263）、`CatalogDialog`（1574+130）、`ImportDialog`（`import.cpp` 尾部约 479 行 + `import.h`）、`ModDependencyDialog`（339+68），另有 `QMessageBox` 安装确认与 `QDialog` 检查详情。
- 测试：`tests/tst_home.cpp` 6103 行、约 397 处控件查找/点击；`tst_qmlshell.cpp` 416 行；`tst_homecontroller.cpp` 132 行；`tst_import*`、`tst_isolation`、`tst_mirror_auth` 直接使用 `Home`/`ImportDialog`/`CatalogDialog`。共 34 套、668 通过、2 项按设计跳过。
- 构建：qmake，`QT += widgets concurrent svg network qml quick`；Kirigami 仅作 QML 运行时模块（`PKGBUILD` depends 含 `kirigami`、`qt6-declarative`、`qt6-svg`），未链接 KF6 C++ 库；`org.kde.qqc2desktopstyle`、`QtQuick.Dialogs` 已安装。
- 主题：启动时 `kde_theme::applyDesktopIntegration` 读 `~/.config/kdeglobals` 设置 QPalette、图标主题与字体（`src/theme.cpp`）；QML 使用 `Kirigami.Theme.*`；`AppearancePage` 支持 system/dark/light 覆盖。

## 目标架构

```
QML（Kirigami，单窗口）
├── Main.qml                    应用窗口：关闭确认、全局导航、按需加载页面、引导向导
├── pages/HomePage.qml          首页：实例列表 + 启动前检查 + 启动/取消 + 窗口策略提示
├── pages/DownloadPage.qml      下载：自动安装 / 手动安装（版本分区+搜索）/ 安装清单 / 进度
├── pages/InstancesPage.qml     实例管理（新建/删除/指派 Java）
├── pages/ImportPage.qml        本地导入（目录 / 实验版压缩包）
├── pages/AccountsPage.qml      玩家身份（离线账号 / 微软登录 / 设备码 / 登出）
├── pages/ModsPage.qml          模组与前置库（ModDependencyApp）
├── pages/SettingsPage.qml      下载源与代理、窗口行为、外观、Java、关闭确认
├── pages/DiagnosticsPage.qml   检查结果与脱敏诊断
├── dialogs/*.qml               安装清单确认、下载源恢复、删除确认、关闭确认、文件选择
└── OnboardingWizard.qml        首次运行引导（现有，全 QML）
C++ 控制器（QObject，无控件依赖；状态来自现有核心）
├── AppController              关闭确认/退出协调、任务取消注册表、窗口动作、导航与全局状态
├── SettingsController         外观/下载源/代理/窗口行为/Java 路径/关闭确认/首次运行引导
├── AccountsController         离线账号、微软登录（浏览器/设备码）、刷新、登出、凭据保护
├── InstancesController        实例列表模型、就绪检查、启动/取消、窗口意图、新建/删除/Java 指派
├── DownloadController         版本清单、版本分区模型、预览与加载器/OptiFine、安装清单、进度/取消、恢复
├── ImportController           本地导入（目录/压缩包）
├── ModsController             模组前置库查询与补齐
├── DiagnosticsController      就绪检查报告、脱敏诊断文本与复制
└── OnboardingController       首次运行引导（现有）
```

- 保留 `qmake`；`launcher.pro` 去掉 `widgets`（若文件选择改用 `QtQuick.Dialogs` 或原生 Qt 对话框桥接，则不再链接 QtWidgets）；`tools/cli.pro` 不依赖界面文件。
- 核心模块（catalog/install/download/java/launch/instances/import/moddeps/readiness/auth/credentials/zip/loader 族）保持并可独立测试；控制器只做状态编排、线程/取消、QML 暴露与信号通知。
- 删除：`src/home.cpp`、`src/home.h`、`src/catalogdialog.*`、`src/moddialog.*`、`src/homecontroller.*`、`import.cpp` 的对话框部分、`--measure-startup`/`--measure-restore` 的 Widgets 路径。
- QML 只通过控制器访问核心；不持有业务状态副本；列表用 C++ `QAbstractListModel`，QML 负责虚拟化展示。

## 详细需求

### A. 关闭与退出（工单 01）

- 仅一个顶层窗口（批 1 过渡期保留经典 Home 时：打开经典窗口即隐藏 QML 窗口，任一可见窗口关闭都走同一关闭流程；批 2 起经典窗口不再存在）。
- 窗口关闭动作统一走 `AppController::requestClose()`：不直接接受关闭事件，弹出确认对话框。弹窗说明：
  - 空闲：确定要退出启动器吗？
  - 有在途任务：列出「下载/安装」「微软登录」「启动准备」等，说明确认后将取消，已下载部分保留下次续传；
  - 游戏运行中：说明游戏将继续运行。
- 确认（`confirmClose()`）：标记退出中 → 调用所有已注册取消回调 → 有界等待（总 ≤1.5 s，期间不阻塞事件处理）→ 游戏已启动则 `detach()` → `QCoreApplication::quit()`；重复触发幂等。
- 取消（`cancelClose()`）：关闭弹窗，任务继续。
- 任务取消注册表：登录（引导 + 账号）、下载/安装（含元数据请求与在途 Range 分块）、版本清单取数、模组前置库、启动准备、就绪检查；取消后保留 `.part`/`.part.meta`，安装返回「已取消」状态而非失败。
- 禁止让阻塞任务停留在全局 `QThreadPool`：登录 worker 与下载/安装使用受管线程池/任务；退出前 `clear()` + 有界等待。所有 `QNetworkReply` 在取消/退出时 abort。
- 窗口策略（保持原样 / 隐藏后恢复 / 完全退出）保留语义并作用于 QML 窗口；退出中收到的 Restore 忽略；「完全退出」先 detach 游戏再退出启动器。
- 验证入口：保留 `--measure-startup`；新增 `--quit-after <ms>`（仅验证用：模拟点关闭并自动确认，用来测量真实进程退出耗时与残留）。`--measure-restore` 若保留则改由 InstancesController 报告时点。

### B. 下载引擎（工单 02）

保持语义：断点续传（`.part`/`.part.meta` 与区间合并）、SHA1/MD5 校验、锁定下载源（仅官方/仅 BMCLAPI/自动）、逐文件失败回退规则、类别可用性、系统代理 + 应用内覆盖、凭据不入日志、源统计。

改造：
1. **连接复用**：共享/线程局部 `QNetworkAccessManager` 池（含 HTTP/2 与 keep-alive），全流程复用；BMCLAPI 签名重定向后复用 CDN 连接；重定向与探测不再每请求新建 QNAM。
2. **按慢换源**：自动模式下，单文件/分块在观测窗口内吞吐低于阈值（如首 1–2 s < 128–256 KB/s）时中止并切换另一来源；保持校验值要求与锁定源不换源；记录来源健康度，后续文件优先健康源；探测缓存失败时允许更短 TTL 重探；不因 429 反复换源，遵守退避。
3. **并发与分块**：默认文件并发 8–12、单文件分块 4–6 路（≥4 MB 且可校验且非锁定单源时），全局在途连接预算约 32；分块独立重试，失败不清空已完成区间；服务端忽略 Range 时按现有语义从 0 单连接重下；429/非 206 只降级该文件；提供下载档位（平衡/低占用/高速）与可选限速（KB/s），默认平衡、不限速。
4. **元数据并行**：把 `downloadMetadataBatch` 接入真实多 URL 调用点（版本描述与 Java 清单等无依赖请求并行；资源索引取回后与文件下载重叠）；安装阶段消除无依赖的串行等待（Java 运行时与游戏文件下载可重叠，受全局并发预算约束）。
5. **进度**：加入在途字节（当前文件已收字节 + 已完成字节），`DownloadProgress` 增加 `receivedBytes`/`currentFile` 等；通过信号节流（约 100 ms）上报，QML 不轮询；取消时上报已取消。
6. **取消**：`DownloadFetch` 增加取消/进度接缝与 abort；取消保留断点并可续传（续传测试）。
7. **复用判定**（可选加分）：已存在文件按「路径+大小+修改时间」缓存校验结果，命中则免全量哈希；缓存失效或任一不匹配回退全量哈希，测试覆盖篡改检测。
8. **验证**：单元测试覆盖连接复用（同一 QNAM/来源计数）、按慢换源、分块局部重试、429/非 206 降级、取消保留断点、in-flight 进度、元数据并行、低占用档；真实网络对比改造前后与同机 HMCL 的 1.20.1 全新安装耗时（写入 evidence）。

### C. 版本分类与下载页（工单 03）

**版本分类**（`VersionClassifier` + `VersionListModel`，纯 C++ 可测）：
- 分区顺序：正式版、快照版、远古版本、愚人节版本；未知类型归「其他」。
- 愚人节版本静态名单（放 `src/versiontypes.h` 并注释来源与更新方法）：`15w14a`、`1.RV-Pre1`、`3D Shareware v1.34`、`20w14infinite`、`22w13oneblockatatime`、`23w13a_or_b`、`24w14potato`、`25w14craftmine`、`26w14a`（待复核）。命中名单者从正式/快照/远古中剥离。
- 快照版细分为：预发布（`-preN`/`-pre-N`）、候选（`-rcN`/`-rc-N`）、普通快照；行内标签分别为「预发布」「候选」「快照」。
- 远古版本行内标 Alpha / Beta。
- 行内显示：版本号、类型标签、发布日期（本地日期，年-月-日）、最新正式版/最新快照标记（可选「已安装」标记）。
- 分区折叠：默认展开正式版；快照/远古/愚人节折叠并显示数量；可展开/折叠；记忆本次会话状态。搜索时匹配版本号（不区分大小写，可含类型词），自动展开命中分区，无结果给空态。列表用 `ListView` 虚拟化。

**下载页**：
- 顶部：标题「下载」、搜索框（手动安装列表）、下载源状态（自动/仅官方/仅 BMCLAPI + 当前首选）。
- 「自动安装」：推荐版本（默认最新正式版，可切换最新快照）+ 加载器选择（原版 / Forge / NeoForge / Fabric / Quilt / OptiFine / LiteLoader / Legacy Fabric）+ 「安装」；直接进入安装清单。
- 「手动安装」：左侧版本分区列表；选中某版本后进入/展开详情（宽屏右侧详情，窄屏跳转详情页）：版本信息、Java 要求、加载器选择（族 + 构建，标推荐/测试版，沿用现有上限与提示）、OptiFine 选择（沿用现有本地包/版本选择）、安装清单预览。
- 「安装清单」：分组展示，每组带玩家可读名称与一句说明：
  - 必需项·游戏本体：客户端、依赖库（含原生库）
  - 必需项·游戏资源：资源索引、资源对象
  - 必需项·运行环境：Java 运行时、日志配置
  - 附加组件（可选）：模组加载器及其依赖库、OptiFine 安装包
  - 已可复用：按类别显示可复用条目数与字节，并汇总「预计下载 X · 已可复用 Y」
  - 未知大小项单独提示；缺项（如锁定源不提供的类别）沿用现有恢复语义。
- 安装前确认弹窗：版本与类型、下载源与来源策略、安装位置、加载器、OptiFine、预计下载/可复用、内容分组摘要、Java；确认后开始安装。
- 安装进度：阶段名、总进度（含在途字节）、已下载/总量、文件计数、当前文件、来源统计、取消按钮；取消后显示「已取消，可续传」并保留断点；失败显示原因与恢复入口（缺项恢复、重试、切换来源）；完成后显示结果与「启动/返回」。
- 「其他下载」：模组 / 整合包 / 资源包 / 光影包四个入口卡片，显示「即将提供」占位（本次不实现功能）。

### D. 主题与低占用（工单 08）

- 继续 KDE 主题同步：全部 QML 用 `Kirigami.Theme` 语义色，不写死颜色；图标用 Breeze 主题名（`Kirigami.Icon` / `icon.name`）；字体沿用系统设置；跟随 KDE 明暗切换与外观覆盖（system/dark/light）；控件风格在可用时使用 `org.kde.desktop`；不恢复 `QT_QPA_PLATFORMTHEME=generic` 与硬编码 QSS。
- 低占用：单窗口；页面按需实例化（未访问页面不加载）；列表虚拟化；C++ 模型；无轮询定时器（进度/登录倒计时仅在任务活跃期间存在）；无持续动画/装饰性动效；退出时释放引擎与控制器；不引入常驻后台进程；不新增第三方依赖（Kirigami 已是运行时依赖）。
- 基线已测（2026-12-25，真实 KDE Wayland，`build-baseline/app`，详见 `docs/evidence/qml-rewrite-validation.md`）：空闲 RSS 中位 223,946 KiB（Wayland 硬件渲染；offscreen 82–84 MiB；软件渲染 94,220 KiB）；`--measure-startup` 7 次中位 144.20 ms（该入口跳过 QML 外壳、只测 Widgets Home 首帧）；正常启动 QML 首帧热态中位 351.3 ms、空缓存冷启动 2.2–3.4 s；空闲 10 s CPU 0.00%；依赖含 `libQt6Widgets`；二进制 4,088,616 B；QML 1,047 行、Widgets 界面约 6.8k 行。
- 低占用验收口径：① 硬件渲染（默认，用户选择）空闲 RSS 不劣于基线（Wayland 渲染路径约占 130 MiB，不强制 -20%）；② 「低占用模式」软件渲染（`QT_QUICK_BACKEND=software` 或 `QQuickWindow::setGraphicsApi(Software)`）空闲 RSS 较基线下降 ≥20%（基线 223,946 KiB 的 -20% 线为 179,157 KiB；软件渲染基线 94,220 KiB 已满足，要求新版本不高出同量级或优于基线）；③ 正常启动 QML 首帧热态 ≤ 351 ms，冷启动（无缓存）≤ 1 s 级——把启动时同步源探测移出首帧路径；④ 空闲 10 s CPU <1%；⑤ 不新增运行时依赖；⑥ 包体不增加；⑦ 设置里提供「低占用模式（软件渲染，重启生效）」开关，默认关（硬件渲染），做法记录到 ADR/证据。实测写入 `docs/evidence/qml-rewrite-validation.md`，不达标要说明原因。

### E. 全量 QML 页面与删除 Widgets（工单 04–07）

- 首页：实例列表（可切换、显示版本/加载器/Java 就绪状态）+ 启动前检查 + 启动/取消 + 启动日志（阶段与失败诊断）+ 窗口策略提示 + 快捷入口（新建实例、导入、添加模组、下载版本）。
- 实例管理：新建实例（选游戏版本/加载器，复用下载控制器）、删除（确认）、指定/跟随 Java、实例目录打开。
- 导入：本地游戏目录导入（选择目录/版本文件夹）与实验版压缩包导入（现有语义：复制选定内容、保留原处、回滚/重复导入）。
- 账号：离线账号创建/选择/删除；微软账号浏览器登录、设备码登录、取消、刷新、登出；凭据保护状态；多账号并存。
- 模组：选择实例、查询 Fabric API 等前置库、核对 SHA1/大小、补齐到实例。
- 设置：外观（system/dark/light）、下载源（自动/仅官方/仅 BMCLAPI）、代理（系统/直连/自定义 HTTP/SOCKS5 + 认证，凭据不回显）、下载档位（平衡/低占用/高速，可选限速）、窗口行为（保持/隐藏后恢复/完全退出）、关闭时确认、Java 路径、重新运行首次运行引导。
- 日志/诊断：就绪检查逐项结果、脱敏诊断文本、复制。
- 首次运行引导：保留现有 5 步条件式向导与登录逻辑，样式统一到新设计，纳入新控制器体系。
- 删除 Widgets：`src/home.*`、`src/catalogdialog.*`、`src/moddialog.*`、`src/homecontroller.*`、`import.cpp` 对话框部分；`launcher.pro` 移除 widgets（如仍需要则记录原因）；删除「打开经典界面」；删除失败回落 Widgets 的路径（加载失败显示明确错误页）。
- 测试迁移：把 `tst_home.cpp` 的覆盖按主题迁到控制器/模型测试（就绪与启动、窗口策略、账号与微软登录、实例管理、导入、模组、下载源、诊断、Java 指派），保留既有断言语义；`tst_qmlshell` 改为新外壳的 offscreen QML 测试；`tst_import*`、`tst_isolation`、`tst_mirror_auth` 改为驱动控制器；不得净删覆盖，逐项在测试清单中记录旧测试 → 新测试映射。

## 实施工单

- [01 关闭确认与优雅退出](./issues/01-close-and-quit.md)
- [02 下载引擎重写与吞吐验证](./issues/02-download-engine.md)
- [03 版本分类模型与下载控制器](./issues/03-version-classification-and-download-controller.md)
- [04 应用外壳与 QML 下载页（批 1）](./issues/04-app-shell-and-download-page.md)
- [05 首页实例与启动、实例管理、本地导入 QML（批 2）](./issues/05-home-instances-and-import.md)
- [06 账号、模组、设置、诊断与引导 QML（批 3）](./issues/06-accounts-mods-settings-diagnostics-onboarding.md)
- [07 删除 Widgets 界面层与测试迁移](./issues/07-remove-widgets-ui-and-tests.md)
- [08 主题同步与低占用基线/验收](./issues/08-theme-and-low-footprint.md)
- [09 构建、交叉编译与真实会话验证/文档收口](./issues/09-validation-and-docs.md)

## 验证与验收

- `scripts/check.sh` 全部套件通过；新增/迁移测试通过；`qmllint` 全部 QML 无错误；`desktop-file-validate` 通过。
- 真实 KDE Wayland 会话：启动 → 进入下载页 → 安装 1.20.1（或可用版本）→ 启动游戏 → 关闭确认/取消/确认退出，确认无残留进程（任务活跃时也成立）；隐藏后恢复与完全退出策略复测。
- 下载：真实网络记录改造前后同版本安装耗时与来源统计；与同机 HMCL 对比（若环境允许）；记录无法达成或不达标项。
- 版本分类/下载页：愚人节/远古/快照/正式版分区正确（以取回的官方清单核对）；搜索、折叠、自动/手动安装、加载器选择、安装清单、进度/取消/恢复逐项验证。
- 低占用：基线 vs 新版本对照表（RSS、首帧、空闲 CPU、包体、依赖），写入 evidence。
- 跨平台：Linux 实机验证；Windows/macOS 仅保证交叉编译通过（沿用 2026-12-22 用户指示）；不运行非本机平台测试。
- 文档：spec、ADR 0006、GLOSSARY、spec-status、README、证据文件更新。

## 实测结果与偏差

对照「验证与验收」与工单 04/08 目标（数据见 `docs/evidence/qml-rewrite-validation.md` §5；最终构建 `build-clean/app`，4,724,816 B，sha256 `06ad8fecbd2c0bf13b21c66a1e71bc37c4e27c5fa9c7a5ba8f23ab9b090c5df2`，2026-12-26 真实 KDE Wayland 会话）：

- **自动化测试**：45 套件 **747 passed / 0 failed / 2 skipped**（`importzip` 真实实验包 1 项、`compat` 冻结缓存 1 项，按设计跳过）；按 `scripts/check.sh` 同一命令行逐套件构建运行（受单次工具调用 120 s 上限分批判量，未在一次 `./scripts/check.sh` 调用内完成）。`qmllint` 17 个 QML 文件 0 errors / 147 warnings（unqualified access、`var` 提升等，非阻断）；`desktop-file-validate` 通过；`tools/cli.pro` 构建通过。
- **首帧**：热态 attach（Wayland 首个 `attach`，7 次中位）基线 358.05 ms → 最终 **346.18 ms**（**−3.3%，达成**「不慢于基线」）；冷启动（空缓存/新临时 HOME）基线 2,619.13 ms → 最终 **562.27 ms**（**−78.5%，达成** ≤1 s 级；首次后台源探测约 1.7–4.3 s 完成，写 `mirror-probe.json` 并更新首选源）。`--measure-startup` 改为 QML 首帧口径：热态 7 次中位 345.23 ms、冷 2 次中位 646.68 ms；旧 144.20 ms 是 Widgets Home 首个 Paint，**不可直接比较**。
- **低占用（软件渲染）**：`render.json` `lowFootprint=true` 时 RSS 中位 **108,940 KiB**（基线证据页 223,946 KiB，**−51.4%**；同口径重测基线 208,548 KiB，−47.8%），**达成**目标线 ≤179,157 KiB；空闲 10 s CPU 0.00%；但较基线软件渲染对照（`QT_QUICK_BACKEND=software`）97,328 KiB 仍 +11.9%。
- **硬件渲染 RSS**：230,384 KiB vs 同口径重测基线 208,548 KiB（**+10.5%**，较基线证据页 223,946 KiB 为 +2.9%）——**未达**「硬件模式下 RSS 不高于基线」；未做受控归因（基线补充实验显示约 130 MiB 来自 Wayland/EGL/OpenGL 硬件路径，预计硬件路径与 QML 场景/模型体量均有贡献）。空闲 10 s CPU 0.00%（ctxt 0）；线程硬件 25 / 低占用 15（基线 22–23）。
- **依赖与包体**：`ldd` 无 `libQt6Widgets`（**达成**删除 Widgets 链接）；Qt6 库 12 个（另加 `libqt6keychain.so.1`），无 KF6 C++ 链接；`depends` 8 → 9 项，新增 `qqc2-desktop-style`（建议运行时依赖，缺失时回退 Qt 默认、不阻断）；二进制 4,088,616 → **4,724,816 B（+15.6%，均 not stripped）**——**未达**「包体不增加」；未用同方式重打 PKGBUILD 包，包体对比缺失（建议后续 strip 后同方式对比）。
- **下载**：1.12.2 全新安装（含 Java 8）改造前 187.5 s → 改造后 **75.1 s** 中位（约 **2.5×**；6 次 0 失败）；**HMCL 同机对比缺失**（未安装）；1.20.1 文件数约 2.7 倍未作基准；1.20.1 真实 UI 全量安装到完成**未跑**（真实会话只验证启动安装 + 5 s 取消 + 断点保留）。
- **真实会话**：6 页截图（`home/download/settings/accounts/instances/mods-final.png`，1040×720）；下载页真实清单 936 版本、1.20.1 预览；安装 1.20.1 5 s 取消：`progress value=0.071`、`files=55/3632`、`partExists=1`、`partBytes=23,028,853`、`state=cancelled`「已取消，可续传」；空闲 `--quit-after 1000` 退出 67 ms（requestClose→返回 1319.52 ms）、无残留；6 页 0 QML 错误。**未复测**：游戏运行中关闭（`detach` 由 `tst_quit` 覆盖）、首次引导→启动→实例→导入→账号→模组→设置→诊断→退出全流程真实冒烟、真实微软登录/KWallet。
- **未做/未达项**：Windows/macOS 交叉编译（本轮环境无 llvm-mingw/Qt 目标包；`scripts/cross-build-windows.sh --fetch` 可在具备工具链时执行；沿用 2026-12-22 非本机仅编译验证约定）；模组/整合包/资源包/光影包下载只预留入口；愚人节名单 `26w14a` 待人工复核；账号页「登录失败可复制诊断」未提供（启动/就绪失败可复制）；浅色/深色外观覆盖只作用于 Qt 调色板，QML/Kirigami 配色仍跟随 KDE 系统配色（`settings-light-final.png` 记录，沿自上一版；默认跟随系统正常）；工单 07 的 Widgets 删除已达成，但其全流程真实冒烟未跑。
- **下载页空闲 RSS（补充）**：硬件 250,160–251,808 KiB（30 线程）、软件 118,760–123,028 KiB（16 线程），CPU 0%；高于首页约 10–20 MiB。

## 非目标

- 不实现模组/整合包/资源包/光影包的下载功能（仅预留入口）。
- 不改 qmake 构建体系；不引入 CMake。
- 不新增第三方下载库或网络依赖；不复制 HMCL 源码。
- 不改变既有已验收语义：断点续传、校验、锁定下载源、实例隔离、导入不移动原文件、凭据脱敏、首次运行条件式向导。
- 不要求 Windows/macOS 实机运行验证。
