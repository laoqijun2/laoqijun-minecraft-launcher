# 04: 应用外壳与 QML 下载页（批 1）

**What to build:** 单窗口 Kirigami 外壳（导航：首页/下载/账号/设置 + 按需加载页面 + 关闭确认对话框），以及 HMCL 式 QML 下载页：自动安装、手动安装（版本分区、搜索、版本详情、加载器/OptiFine 选择）、安装清单预览与确认、安装进度/取消/恢复、其他下载入口占位。批 1 中首页可暂为摘要 + 「打开经典界面」，账号/设置可暂为占位，待 05/06 替换。

**Status:** ready-for-agent

**Blocked by:** 01（关闭确认对话框与 AppController）、03（DownloadController/VersionListModel）。

## 验收条件

- [x] `qml/Main.qml` 重写为单窗口：`Kirigami.ApplicationWindow` + 常驻导航（首页/下载/账号/设置，图标用 Breeze 主题名，`Kirigami.Icon`）；页面按需实例化（`Loader`，未访问不加载）；关闭时 `onClosing` 调 `app.requestClose()` 并拦截默认关闭；关闭确认对话框显示 `app.quitDialogVisible` 与说明文案，按钮「退出启动器」「取消」。 （已达成：最终常驻导航 6 项——首页/下载/实例/模组/账号/设置，由 05/06 扩展；`Loader` 按需加载；`onClosing` 调 `requestClose()` 并拦截；关闭确认弹窗绑定 `app.quitDialogVisible`；`tst_qmlshell`/`tst_qmlpages` 覆盖）
- [x] 仅用 `Kirigami.Theme` 语义色与系统字体/图标；无写死颜色、无硬编码 QSS；明暗随 KDE 与外观覆盖切换；非必要动画关闭。 （已达成：`Kirigami.Theme` 语义色、Breeze 图标、系统字体；无写死颜色/QSS；明暗随 KDE 与外观覆盖；非必要动画关闭；真实会话截图见 validation §5.4）
- [x] 首页（批 1 过渡）：显示实例数量/当前实例/Java/下载源/外观摘要；「打开经典界面」；「重新运行首次运行引导」；「刷新」。不出现「安装游戏/创建实例」等尚未迁移的入口误导（可给指引）。 （过渡态已由 05/06 的最终首页/实例页/账号/设置替换；07 删除经典入口；最终首页显示实例/Java/身份/源/外观，并含启动、导入、诊断等）
- [x] `qml/pages/DownloadPage.qml`： （已达成：顶部搜索/源状态；自动安装（推荐版本+加载器）；手动安装（分区列表/搜索/预览/加载器/OptiFine/清单分组）；真实会话 936 版本与 1.20.1 预览见 validation §5.4）
  - 顶部：标题、搜索框、下载源状态（自动/仅官方/仅 BMCLAPI + 首选源）。
  - 自动安装卡片：推荐版本（默认最新正式版，可切最新快照）+ 加载器选择（原版/Forge/NeoForge/Fabric/Quilt/OptiFine/LiteLoader/Legacy Fabric）+ 「安装」→ 安装清单。
  - 手动安装：左侧版本分区列表（`ListView` + `VersionListModel`；分区头可折叠并显示数量；默认仅正式版展开；行显示版本号、类型标签（正式版/快照/预发布/候选/Alpha/Beta/愚人节）、发布日期、最新标记）；搜索跨全部分区、命中自动展开、空态提示；选中版本后加载详情（宽屏右侧/窄屏详情）：版本信息、Java 要求、加载器族与构建、OptiFine 选择、安装清单分组预览。
  - 安装清单：五个分组（必需项·游戏本体 / 必需项·游戏资源 / 必需项·运行环境 / 附加组件（可选）/ 已可复用），每项玩家可读名称与一句说明，显示条目数/大小/可复用/未知；汇总「预计下载 X · 已可复用 Y」。
  - 安装前确认对话框：版本与类型、下载源与来源策略、安装位置、加载器、OptiFine、预计下载/可复用、内容分组摘要、Java；确认后开始安装；取消则回到详情。
  - 安装进度对话框/页：阶段、进度条（含在途字节，不轮询）、已下载/总量、文件计数、当前文件、来源统计、取消按钮；取消后显示「已取消，可续传」；失败显示原因与恢复入口（缺项恢复/重试/切换来源）；完成显示结果与「启动/返回」。
  - 「其他下载」：模组/整合包/资源包/光影包四个占位入口（「即将提供」，禁用或点击提示）。
- [x] 过渡期保留经典 Home：点击「打开经典界面」由 `AppController` 隐藏 QML 窗口并显示经典 Home；关闭经典 Home 走关闭确认；隐藏/恢复/首帧测量仍可用。 （过渡项已随 07 删除经典 Home 失效；单窗口达成；窗口策略作用于 QML 主窗口，`tst_quit`/`tst_qmlshell` 覆盖）
- [x] 启动不阻塞：把 `src/main.cpp:180-181` 的同步源探测移出首帧路径（后台线程异步探测，完成后更新首选源与下载页/设置状态；写入 `mirror-probe.json` 缓存并遵守 TTL/锁定语义）；冷启动（无缓存）首帧 ≤ 1 s 级；正常启动 QML 首帧热态 ≤ 351 ms（基线，同机同会话）；提供 `--measure-qml-startup` 或等价入口记录 QML 首帧（`--measure-startup` 语义在报告说明）。 （已达成：同步源探测移出首帧，后台异步写 `mirror-probe.json` 并更新首选源；冷启动 2,619.13 → 562.27 ms（−78.5%）；热态 attach 346.18 ms；`--measure-startup` 改为 QML 首帧口径）
- [x] 设置读取：`main.cpp` 加载 QML 前读取「低占用模式（软件渲染，重启生效）」开关（`setup.json` 或独立设置，字段与 06 设置页对齐）并应用；默认硬件渲染。 （已达成：`main.cpp` 加载 QML 前读 `render.json` 的 `lowFootprint`，默认硬件；设置页 06 写入，重启生效；低占用 108,940 KiB）
- [x] QML 测试：更新 `tests/tst_qmlshell.cpp`（offscreen）覆盖：导航切换与按需加载、DownloadPage 分区/搜索/选中/详情/清单分组渲染、安装确认到进度/取消状态、关闭确认弹窗出现与取消/确认动作（用注入的假控制器或真实控制器）；`qmllint` 全部 QML 通过。 （已达成：`tst_qmlshell` 10、`tst_qmlpages` 7；`qmllint` 17 文件 0 errors / 147 warnings（非阻断））
- [x] 真实 KDE Wayland 会话冒烟：启动→下载页→选版本→查看清单→确认安装→取消→再次安装续传；视觉检查主题跟随；截图/记录写入 evidence。 （已达成：真实会话启动→下载页→936 版本→1.20.1 预览→安装→5 s 取消→断点保留；6 页主题/截图；同 UI 会话从断点续传到完成未单独取证，由 `tst_qmlshell::installConfirmProgressCancelAndResume`、`tst_downloadengine`/`tst_install` 与 CLI 1.12.2 完整安装基准覆盖）

## 说明

批 1 结束后 `CatalogDialog` 不再从主入口打开，但可暂留到 07 删除；09 统一收口。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 实现：`qml/Main.qml` 重写为单窗口 `Kirigami.ApplicationWindow`（最终 6 项导航：首页/下载/实例/模组/账号/设置；`Loader` 按需加载；`onClosing` 调 `app.requestClose()`；关闭确认对话框）；`qml/pages/DownloadPage.qml` 按 HMCL 式分区/搜索/自动与手动安装/安装清单五分组/进度/取消恢复；`DownloadController`、`VersionListModel` 接入；`--start-page`、`--screenshot`、`--verify-download*`、`--verify-install` 验证入口保留。
- 体验修复（后续提交）：`ImportDialog` 的 `BusyIndicator running: parent.visible` 消除空闲 CPU 100–280%；`main.cpp` 在 KDE 下选用 `org.kde.desktop` 避免 `org.kde.breeze` 持续重绘；`ImportDialog` 改 `Loader` 懒加载（首帧 393→346 ms）。见 validation §5.3。
- 验证：`tst_qmlshell` 10 passed（导航/按需加载/占位重试/关闭确认/引导/下载页/确认-进度-取消-续传/失败恢复）；`tst_qmlpages` 7 passed；45 套件 747 passed / 0 failed / 2 skipped；`qmllint` 0 errors / 147 warnings。
- 真实会话：启动→下载页（936 版本）→1.20.1 预览→安装→5 s 取消（`progress value=0.071`、`files=55/3632`、`state=cancelled`、`partExists=1`、`partBytes=23,028,853`）→空闲退出无残留；6 页截图 `docs/evidence/screenshots/*-final.png`（1040×720，暗色 Breeze，高亮 `#3DAEE9`）。见 [qml-rewrite-validation.md](../../../docs/evidence/qml-rewrite-validation.md) §5.4。
- 遗留：同 UI 会话内从断点续传到完成未单独取证；1.20.1 真实 UI 全量安装到完成未跑；真实会话未逐项做全页面点击流。
- 提交：`2083cbc`；批 1 历史证据见 `docs/evidence/qml-rewrite-shell-download-validation.md`（顶部已加说明）。
