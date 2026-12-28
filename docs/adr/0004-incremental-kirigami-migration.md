# 增量迁移到 Kirigami/QML 以实现 KDE 主题同步

工单 30 的实测结论是在当时的 Qt Widgets 实现上保留 Widgets、不做 Qt Quick 重写；但用户随后要求启动器的 UI 与本机 KDE 桌面保持一致，并明确选择迁移到 Kirigami/QML。Kirigami 原生跟随 KDE 配色与图标主题，而现有 Widgets 界面使用硬编码深色样式并在 KDE 下强制 `QT_QPA_PLATFORMTHEME=generic` 回退，无法自然跟随系统外观。

决定保留 qmake 构建、全部 C++ 核心逻辑（下载、安装、登录、实例、导入）与现有 QtTest 套件，以增量方式引入 Kirigami/QML：先构建首页与首次运行引导外壳，其余对话框按页面逐步替换，同时让暂存的 Widgets 对话框改读系统 QPalette/KColorScheme。这样既满足 KDE 主题同步，又避免一次性重写 3 万余行 Widgets 代码带来的功能与测试回归；代价是短期内维护 QML 与 Widgets 两套界面层，并需在真实 KDE 会话中复测移除 generic 回退后的启动耗时。
