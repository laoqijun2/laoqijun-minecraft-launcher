# 04: Kirigami/QML 增量外壳

**What to build:** 在不重写 C++ 核心、不引入 CMake 的前提下，引入 Kirigami/QML 界面外壳。

**Status:** ready-for-agent

**关联:** [ADR-0004](../../../docs/adr/0004-incremental-kirigami-migration.md)

## 验收条件

- [x] qmake 构建加入 Qt Quick/Qml 模块与 QML 资源；Kirigami QML 模块在运行时加载，无需安装 cmake/ninja。
- [x] C++ 后端以可注入上下文暴露给 QML（Java、外观、下载源/代理、登录、启动状态），现有 28 套 QtTest 继续通过。
- [ ] 首页与首次运行引导使用 Kirigami/QML；其余 Widgets 对话框按页面逐步替换并统一读取系统配色。

## 实施记录

- Kirigami/QML 首次运行引导已落地；`qml/Main.qml` 的主页面仍是占位页，实际主窗口仍由 `Home` Widgets 承担（但所有配色已改为读取 KDE 调色板）。后续按页面逐步替换。
