# 批 2/3 控制器与测试迁移映射（工作稿）

来源：arch-map 只读调查（2026-12-25）+ 主代理复核。用于 04/05/06/07 分工对齐；以代码为准，发现偏差在实现时更新本文件。

## 对象与命名约定

- 控制器为 QObject，不依赖 QWidget/QApplication；构造后可注入接缝（fetch/download/readiness/launch prepare/auth/browser/callback/credential persistence 等），便于 QTest 直接实例化。QTest 用 QCoreApplication 或 QGuiApplication + QT_QPA_PLATFORM=offscreen。
- 状态只在控制器/核心保存一份；QML 只绑定属性/模型并调用 Q_INVOKABLE；列表用 C++ QAbstractListModel；不使用轮询定时器（进度/倒计时仅任务活跃时存在，由进度回调或 QTimer 单次调度）。
- main.cpp 上下文属性：`app`（AppController）、`settings`（SettingsController）、`accounts`（AccountsController）、`instances`（InstancesController）、`downloads`（DownloadController）、`importer`（ImportController）、`mods`（ModsController）、`diagnostics`（DiagnosticsController）、`launcher`（OnboardingController，沿用现有 OnboardingWizard 及 qml/pages/* 的 controller 绑定，避免大改向导）、`kdeColorScheme`（沿用）。
- objectName 约定（供 tst_qmlshell findChild）：页面 page-home / page-download / page-instances / page-import / page-accounts / page-mods / page-settings / page-diagnostics / page-onboarding；关闭确认 quitConfirmDialog；安装确认 installConfirmDialog；安装进度 installProgressDialog；导入 importDialog；删除确认 deleteInstanceDialog；各页主要按钮沿用语义名（如 launchButton、cancelLaunchButton、installButton、cancelInstallButton、closeQuitDialogButton、confirmQuitButton、searchField、versionList、sourceCombo、windowPreferenceCombo、appearanceCombo…）。
- 页面按需实例化：`Main.qml` 用 Loader/StackLayout 按当前导航项加载页面；未访问页面不创建；重页面离开时可释放（状态在控制器）。

## 控制器职责与提取来源（以 arch-map 行号为准，重构时可能漂移）

| 控制器 | 职责 | 主要来源 |
| --- | --- | --- |
| AppController（quit-fix 已建） | 关闭确认/退出协调、任务取消注册表、窗口动作（hide/restore/quit/仅一个可见窗口）、关闭时确认设置、detach 游戏 | src/main.cpp:213-235、home.cpp:962,1010-1043、windowpolicy.* |
| SettingsController | 外观 system/dark/light（setup.json + kde_theme::applyAppearanceOverride）、下载源（source.json）、代理（proxy 配置）、下载档位/限速、窗口行为（window.json）、关闭时确认、Java 路径、重新运行引导；变更通知相关控制器 | home.cpp:962-1008、theme.cpp、homecontroller 的只读状态、downloadsupport 的 proxy 配置 |
| AccountsController | 离线账号创建/选择/删除；微软登录状态机（浏览器 loopback + PKCE、设备码、取消、刷新、登出、多账号、凭据保护/持久化、选择记忆）；账号切换通知实例页 | home.cpp:614-950,1854-1979、accounts.cpp、auth.cpp、credentials.cpp；登录取消接 AppController |
| InstancesController | 实例列表模型（名称/版本/加载器/Java/就绪状态/选中）；就绪检查（Readiness/checkLocalGame）；启动/取消（prepareLaunch、GameLauncher 阶段、启动成功才触发窗口策略、失败诊断）；新建/删除（回滚语义）；Java 指派/跟随；实例目录；恢复上次选择 | home.cpp:1073-1184,1219-1372,1394-1550,1551-1775,1776-1842,1998-2120、instances.*、readiness.*、launch.*、gameruntime.* |
| DownloadController（download-domain 已建） | 版本清单、版本分区模型、预览、加载器/OptiFine、安装清单分组、安装/取消/恢复、进度 | catalogdialog.cpp:397-1015,1158,1275-1442；catalog.cpp、install.cpp、loader 族、optifine*、java.cpp |
| ImportController | 本地目录导入与实验版压缩包导入（预览、进度、取消、回滚、重复导入）；不移动原文件 | import.cpp 逻辑部分（ImportApp 等）；ImportDialog(import.cpp:1712-2061) 仅作行为对照 |
| ModsController | 选择实例、查询 Fabric API 等前置库（Modrinth 官方、SHA1/大小核对、缓存）、确认、下载到实例 mods 目录、进度/取消/失败 | moddeps.*、home.cpp:1471-1524、moddialog.cpp（行为对照） |
| DiagnosticsController | 就绪检查逐项结果、脱敏诊断文本、复制（规则沿用 diagnostics.cpp / home.cpp:1017-1043,1374-1392） | diagnostics.*、home.cpp 诊断部分 |
| OnboardingController | 首次运行条件式引导（保持现有，接入 AppController 取消与 SettingsController/AccountsController） | onboarding.*、qml/OnboardingWizard.qml、qml/pages/* |

## 页面与控制器

- 首页 HomePage：InstancesController（实例切换、就绪、启动/取消、阶段/失败/诊断入口）+ AppController（窗口策略提示）+ SettingsController（Java/来源摘要）；快捷入口跳转下载/实例/导入/模组。
- 下载页 DownloadPage：DownloadController + VersionListModel + AppController（关闭/确认）+ SettingsController（来源状态/档位入口）。
- 实例页 InstancesPage：InstancesController + DownloadController（新建实例选择版本/安装）+ AppController（删除确认）。
- 导入页 ImportPage/对话框：ImportController + AppController。
- 账号页 AccountsPage：AccountsController + SettingsController（凭据保护状态）。
- 模组页 ModsPage：ModsController + InstancesController（选实例）。
- 设置页 SettingsPage：SettingsController（+ AppController 关闭确认、OnboardingController 重开）。
- 诊断页 DiagnosticsPage：DiagnosticsController + InstancesController（当前检查）。
- 关闭确认：AppController + qml/QuitConfirmDialog.qml（quit-fix 已建）。

## tst_home.cpp（75 测试）迁移映射

原文件 6103 行、约 397 处控件操作；按行为规格迁移，不净删覆盖。建议拆分为：
- `tests/tst_instances.cpp`（InstancesController/Launch + 就绪 + 窗口策略相关控制器行为）：1193-1263 空态/缺客户端/检查中关闭；1249-1669 启动、阻塞准备、失败、过期准备、真实解压响应；2279-3412 实例切换/创建删除/Java 指派/恢复/自动检查/版本刷新；3604-3917 窗口策略（保留 tst_window 纯策略测试，另加控制器/窗口意图）；1998-2120 启动阶段与失败诊断（可并入）。
- `tests/tst_downloadcontroller.cpp` 已由 download-domain 建（版本浏览/预览/加载器/安装/OptiFine 对应 1670-1897、3918-5404、5486-5852 中原经 CatalogDialog 的部分）；04/07 对照补齐缺口：catalog 加载中可操作、切版本丢弃过期预览、Alpha/Beta 原始 id、加载失败重试、关闭预览不改文件、加载器取数在途关闭不崩、安装/失败恢复/锁定恢复/来源统计/Quilt/LiteLoader/LegacyFabric/NeoForge/OptiFine/Forge 预览与安装。
- `tests/tst_accounts.cpp`（AccountsController + 登录）：1898-2278 账号选择启动、微软登录成功/失败/未注册/取消/关窗立即返回/设备码；6026 刷新失败保持账号。
- `tests/tst_mods.cpp`：5404-5486 模组预览/安装/取消冲突。
- `tests/tst_diagnostics.cpp` 已有（diagnostics.cpp 核心）；补控制器脱敏/复制/失败诊断展示：3723-3917、1017-1043。
- `tests/tst_qmlshell.cpp`：重写为新外壳 offscreen 测试（导航/按需加载、下载页分区/搜索/清单、关闭确认、各页关键状态）；保留原 7 个向导页面测试或迁移到向导测试。
- `tests/tst_homecontroller.cpp`：随 HomeController 删除而删除或转为 SettingsController 只读状态测试。
- `tests/tst_import.cpp`（11：ImportApp 6 保留，ImportDialog 5 改写为 ImportController）、`tst_importzip.cpp`（16：14 保留，2 个对话框测试改写）、`tst_isolation.cpp`（3：2 保留，homeSelectsAndLaunches 改写）、`tst_mirror_auth.cpp`（3 全改为 AccountsController/Home 等价流程）。
- 其余核心套件（install/catalog/optifine/forge/fabric/…）不依赖 Home，保持原样。

## 迁移顺序（05 → 06 → 07）

1. 05：先建 InstancesController/ImportController 并把对应 tst_home 测试改为控制器测试（保持绿），再写 HomePage/InstancesPage/ImportPage 与经典 Home 移除（此步 Home 仍含账号/模组/设置/诊断 UI 时不能整文件删；可先让 Home 只保留剩余部分或暂留到 06 一次删除——推荐 05 只新增控制器/页面、将 tst_home 中实例/导入/启动测试迁出并在 Home 原文件删去对应 UI；若 Home 删除风险高，05 末保留 Home 仅作账号/模组/设置/诊断桥，06 删除）。
2. 06：建 Accounts/Settings/Mods/Diagnostics 控制器与页面，迁移测试；删除 Home、ModDependencyDialog、HomeController；更新 main.cpp 上下文属性。
3. 07：全仓清理 Widgets、launcher.pro 去 widgets、脚本/测试清单、QML 加载失败错误页、测量入口适配。
