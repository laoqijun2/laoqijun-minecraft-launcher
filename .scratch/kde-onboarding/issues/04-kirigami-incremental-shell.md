# 04: Kirigami/QML 增量外壳

**What to build:** 在不重写 C++ 核心、不引入 CMake 的前提下，引入 Kirigami/QML 界面外壳。

**Status:** ready-for-agent

**关联:** [ADR-0004](../../../docs/adr/0004-incremental-kirigami-migration.md)

## 验收条件

- [x] qmake 构建加入 Qt Quick/Qml 模块与 QML 资源；Kirigami QML 模块在运行时加载，无需安装 cmake/ninja。
- [x] C++ 后端以可注入上下文暴露给 QML（Java、外观、下载源/代理、登录、启动状态），现有 28 套 QtTest 继续通过。
- [x] 首页与首次运行引导使用 Kirigami/QML；其余 Widgets 对话框按页面逐步替换并统一读取系统配色。

## Comments

- Kirigami/QML 首次运行引导已落地；`qml/Main.qml` 的主页面仍是占位页，实际主窗口仍由 `Home` Widgets 承担（但所有配色已改为读取 KDE 调色板）。后续按页面逐步替换。
- 首页外壳已落地：`qml/HomePage.qml` 是 Kirigami 主页面，通过 `src/homecontroller.h/.cpp`（上下文属性 `home`）读取 `setup.json`、账号/实例/凭据/下载源与 KDE 配色，展示实例与 Java、玩家身份、下载源与代理、外观状态；「打开经典界面」进入 Widgets `Home` 完成安装、模组、启动前检查与诊断，「重新运行首次运行引导」切回 Kirigami 向导。`src/main.cpp` 常驻 QML 引擎并在首页/引导切换时同步 `reloadExternalSettings()`；`--measure-startup` / `--measure-restore` 仍直接显示 Widgets 首页，保持原有测量输出语义。新增 `tst_homecontroller`、`tst_qmlshell` 两套集成测试，全部 QML 通过 `qmllint`。
- 复审补充：首次运行引导登录状态改为 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` + `QPointer` 回传 GUI 线程，并由 `OnboardingController::setLoggedIn()` 持久化到 `setup.json`；`FinishPage` 能反映登录结果。QML 页面里从未发出的信号已清理。
- 集成分支收尾：`integration/kde-onboarding` @ `092be36`，最终验证 `scripts/check.sh` 34 套 / 668 passed / 0 failed / 2 项按设计跳过（`importzip` 真实包、`compat` 冻结缓存），`qmllint` 与 `desktop-file-validate` 均通过。证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md) 与 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)。
- 3 项验收条件全部 `[x]` 完成：qmake 构建加入 Qt Quick/Qml 与 QML 资源且运行时加载 Kirigami（无需 cmake/ninja）；C++ 后端经可注入上下文暴露给 QML 且原有 QtTest 继续通过；首次运行引导与 `qml/HomePage.qml` 首页外壳落地，其余 Widgets 对话框按页渐进替换并统一读取 KDE 配色。
