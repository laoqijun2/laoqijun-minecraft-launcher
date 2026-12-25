# 07: 删除 Widgets 界面层与测试迁移

**What to build:** 在 04–06 完成后彻底移除 QtWidgets 界面与依赖，完成测试迁移与清理，确保无「经典首页」、无 Widgets 回落、无死代码。

**Status:** ready-for-agent

**Blocked by:** 04、05、06。

## 验收条件

- [x] 删除文件：`src/home.cpp`、`src/home.h`、`src/catalogdialog.cpp`、`src/catalogdialog.h`、`src/moddialog.cpp`、`src/moddialog.h`、`src/homecontroller.cpp`、`src/homecontroller.h`；`src/import.cpp` 只保留导入逻辑；`launcher.pro` 移除对应条目与 `widgets`（若因不可替代原因保留，记录原因并给出后续计划）。 （已达成：`home.*`、`catalogdialog.*`、`moddialog.*`、`homecontroller.*` 已删除；`import.*` 仅保留导入逻辑；`launcher.pro` 移除条目与 `widgets`；删除行数见 `docs/evidence/widgets-removal.md` §2）
- [x] `src/main.cpp` 使用 `QGuiApplication`（或保持 QApplication 但无 Widgets 链接的记录），无 Widgets 窗口、无回落路径；QML 加载失败显示明确错误页/进程退出并给出原因；`--measure-startup`、`--measure-restore`、`--quit-after` 等验证入口在新架构下工作。 （已达成：`QGuiApplication`、无 Widgets 回落；QML 加载失败输出错误并退出码 2；`--measure-startup`/`--quit-after` 在新架构可用；`--measure-restore` 按设计删除，历史证据已标注）
- [x] 清理：无「经典界面/经典首页」文案与入口；无 `QMessageBox`、`QDialog`、`QTreeWidget`、`QPushButton` 等 Widgets 使用；无用 include/信号/测试接缝清理；`during 1–3` 遗留的兼容层删除。 （已达成：`qml/` 无「经典界面/首页」文案与入口；`src/` 无 Widgets 使用（仅注释/技术术语）；`tst_home`/`ui.pro` 等删除）
- [x] 测试迁移清单（写入 `docs/evidence/qml-rewrite-validation.md` 或 `tests/MIGRATION.md`）：`tst_home.cpp` 每个原测试主题 → 新测试文件/用例；`tst_homecontroller`、`ui.pro`、`isolation.pro`、`mirror_auth.pro`、`import*.pro` 的去向；保证覆盖不净减（新增 QML 测试补足）。 （已达成：迁移清单见 `docs/evidence/widgets-removal-test-migration.md`（套件去向总表、`tst_home` 逐主题映射、`tst_homecontroller`/`mirror_auth`/`isolation`/`import*`/`qmlshell`/`quit` 说明））
- [x] `tests/` 下所有 .pro 可构建；`tools/cli.pro` 可构建；`scripts/check.sh` 全绿并更新套件列表；`qmllint`、`desktop-file-validate` 通过。 （已达成：`tests/` 所有 .pro 可构建；`tools/cli.pro` 构建通过；`scripts/check.sh` 45 套件 747 passed / 0 failed / 2 skipped；`qmllint` 17 文件 0 errors / 147 warnings；`desktop-file-validate` 通过；按同一命令行逐套件构建运行，未单次调用整脚本）
- [ ] 真实 KDE 会话冒烟全流程：首次启动引导 → 下载安装 → 启动游戏 → 实例管理 → 导入 → 账号 → 模组 → 设置 → 诊断 → 关闭退出；无残留进程。 （未做：本轮真实会话未走完「首次引导→下载安装到完成→启动游戏→实例→导入→账号→模组→设置→诊断→退出」全流程；已验证 6 页启动/截图、下载页 936 版本/1.20.1 预览、安装 5 s 取消与断点保留、空闲退出无残留）

## 说明

`tst_home.cpp` 6103 行、约 397 处控件操作，是迁移主体；应优先在 05/06 拆控制器时同步迁移对应测试，本工单只做收尾与彻底删除。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 删除：`src/home.cpp`(2,285)、`home.h`(297)、`catalogdialog.cpp`(1,574)、`catalogdialog.h`(130)、`moddialog.cpp`(339)、`moddialog.h`(68)、`homecontroller.cpp`(125)、`homecontroller.h`(77)；`tests/ui.pro`(29)、`tst_home.cpp`(6,126)、`homecontroller.pro`(14)、`tst_homecontroller.cpp`(132)；`import.cpp` 删 `ImportDialog` 494 行；`theme.cpp` 去 Widgets helper；`main.cpp` 改 `QGuiApplication`；`launcher.pro`/`scripts/check.sh` 去对应条目。见 [widgets-removal.md](../../../docs/evidence/widgets-removal.md)。
- 迁移：`MicrosoftAuthSetup` → `auth.h`；`ImportDialog` 拆出 `import.h/.cpp` 后删除控件；`AppController` 去掉经典窗口；测试迁到控制器/QML 套件，映射见 [widgets-removal-test-migration.md](../../../docs/evidence/widgets-removal-test-migration.md)。
- 验证：最终二进制 4,724,816 B（sha256 `06ad8fec…`）、`ldd` 无 `libQt6Widgets`、Qt6 库 12 个（另加 keychain）；45 套件 747 passed / 0 failed / 2 skipped；`qmllint` 0 errors / 147 warnings；`desktop-file-validate` 通过；`src/` 无 Widgets 使用。
- 遗留：真实会话全流程冒烟未跑（见上）；`--measure-restore` 已删除（批 1 历史证据顶部已说明）；`--measure-startup` 退出修复记录于 widgets-removal §3.4。
- 提交：`2083cbc`。
