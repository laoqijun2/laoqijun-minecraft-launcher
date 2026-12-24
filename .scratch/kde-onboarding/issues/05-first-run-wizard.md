# 05: 条件式首次运行引导

**What to build:** 参考 Prism Launcher 的 Quick Setup，提供按缺失配置条件显示页面的首次运行引导。

**Status:** ready-for-agent

## 验收条件

- [x] 页面顺序：Java → KDE 外观 → 下载源与代理 → 微软登录（可跳过）→ 完成；不含实例创建。
- [x] 完成状态写入 `setup.json`（按缺失配置条件显示页面，升级时可插入新页）；向导完成前不显示主窗口；之后可在设置中重新打开。
- [x] Java 页提供自动检测/自动下载与内存设置；外观页跟随 KDE 主题并允许覆盖；下载源页提供自动/BMCLAPI 优先/锁定官方及代理模式；登录页触发本机 Client ID 的微软登录流程。
- [x] 完成后不阻塞首页的 1200 ms 延迟清单刷新与「启动前检查」语义。

## Comments

- `setup.json` 写入 `schema: 2`（旧文件按 schema 1 读取，显示全部页面）；`OnboardingController` 暴露 `needJavaPage` / `needAppearancePage` / `needDownloadPage`，`qml/OnboardingWizard.qml` 按这些属性条件插入页面：Java 页仅在 Java 不可用或完成页点击「重新配置 Java」时出现，外观页仅在 `appearance == "system"` 时出现，下载源/代理页仅在 `downloadSourceMode == 0 && proxyMode == 0` 时出现；登录与完成页始终显示。`tst_qmlshell` 覆盖条件页数与强制重配 Java。
- `setup.json` 中的 `minMemoryMb`、`maxMemoryMb`、`autoDownloadJava` 目前由 Java 页读写并展示在完成页摘要，但尚未接入启动 JVM 内存参数或自动下载 Java 流程（仅写入配置，属已知 write-only 字段）。
- `appearance` 的 `dark` / `light` 覆盖已由 `kde_theme::applyAppearanceOverride()` 应用到 `styleHints()->colorScheme()` 与 `QPalette`；`system` 保持 KDE 桌面默认。
- 集成分支收尾：`integration/kde-onboarding` @ `092be36`，最终验证 `scripts/check.sh` 34 套 / 668 passed / 0 failed / 2 项按设计跳过（`importzip` 真实包、`compat` 冻结缓存），`qmllint` 与 `desktop-file-validate` 均通过。证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md) 与 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)。
- 4 项验收条件全部 `[x]` 完成：Java → KDE 外观 → 下载源与代理 → 微软登录（可跳过）→ 完成的条件页顺序；`setup.json` schema 2 记录完成状态、向导完成前不显示主窗口且可在设置中重开；各页功能与登录流程接入；完成后不阻塞首页 1200 ms 延迟清单刷新与启动前检查语义。
