# 07: 删除 Widgets 界面层与测试迁移

**What to build:** 在 04–06 完成后彻底移除 QtWidgets 界面与依赖，完成测试迁移与清理，确保无「经典首页」、无 Widgets 回落、无死代码。

**Status:** ready-for-agent

**Blocked by:** 04、05、06。

## 验收条件

- [ ] 删除文件：`src/home.cpp`、`src/home.h`、`src/catalogdialog.cpp`、`src/catalogdialog.h`、`src/moddialog.cpp`、`src/moddialog.h`、`src/homecontroller.cpp`、`src/homecontroller.h`；`src/import.cpp` 只保留导入逻辑；`launcher.pro` 移除对应条目与 `widgets`（若因不可替代原因保留，记录原因并给出后续计划）。
- [ ] `src/main.cpp` 使用 `QGuiApplication`（或保持 QApplication 但无 Widgets 链接的记录），无 Widgets 窗口、无回落路径；QML 加载失败显示明确错误页/进程退出并给出原因；`--measure-startup`、`--measure-restore`、`--quit-after` 等验证入口在新架构下工作。
- [ ] 清理：无「经典界面/经典首页」文案与入口；无 `QMessageBox`、`QDialog`、`QTreeWidget`、`QPushButton` 等 Widgets 使用；无用 include/信号/测试接缝清理；`during 1–3` 遗留的兼容层删除。
- [ ] 测试迁移清单（写入 `docs/evidence/qml-rewrite-validation.md` 或 `tests/MIGRATION.md`）：`tst_home.cpp` 每个原测试主题 → 新测试文件/用例；`tst_homecontroller`、`ui.pro`、`isolation.pro`、`mirror_auth.pro`、`import*.pro` 的去向；保证覆盖不净减（新增 QML 测试补足）。
- [ ] `tests/` 下所有 .pro 可构建；`tools/cli.pro` 可构建；`scripts/check.sh` 全绿并更新套件列表；`qmllint`、`desktop-file-validate` 通过。
- [ ] 真实 KDE 会话冒烟全流程：首次启动引导 → 下载安装 → 启动游戏 → 实例管理 → 导入 → 账号 → 模组 → 设置 → 诊断 → 关闭退出；无残留进程。

## 说明

`tst_home.cpp` 6103 行、约 397 处控件操作，是迁移主体；应优先在 05/06 拆控制器时同步迁移对应测试，本工单只做收尾与彻底删除。
