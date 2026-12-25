# 09: 构建、交叉编译与真实会话验证/文档收口

**What to build:** 全量验证与文档收口：自动化测试、qmllint、desktop 校验、真实 KDE 会话端到端、下载对比、低占用对比、交叉编译检查、README/规格状态/证据/工单状态。

**Status:** ready-for-agent

**Blocked by:** 01–08。

## 验收条件

- [ ] `JOBS=2 ./scripts/check.sh` 全绿（记录套件数、通过数、按设计跳过数）；`qmllint` 全部 QML 无错误；`desktop-file-validate` 通过；`tools/cli.pro` 构建通过。
- [ ] 真实 KDE Wayland 会话端到端：启动 → 下载页（分区/搜索/自动与手动安装/清单/进度/取消续传）→ 安装 1.20.1（或可用版本）→ 启动进入主菜单 → 关闭确认（取消/确认，空闲/下载中/登录中/游戏运行中）→ 无残留进程；实例、导入、账号、模组、设置、诊断、引导各路径冒烟；隐藏后恢复/完全退出策略复测。截图/日志写入 `docs/evidence/qml-rewrite-validation.md`。
- [ ] 对比数据：下载改造前后同版本耗时与来源统计、同机 HMCL 对比（可行时）；低占用基线 vs 新版本；均写入 evidence，不达标如实记录。
- [ ] 交叉编译：Windows 与 macOS（含 ARM64）只做编译验证（按 2026-12-22 用户指示不做运行测试）；`scripts/` 中现有交叉编译脚本按需更新并在 evidence 记录结果。
- [ ] 文档：`README.md`（功能/构建/依赖/界面说明更新）、`docs/spec-status.md`（工单状态与验证事实）、`GLOSSARY.md`、`docs/adr/0006-*`、`.scratch/qml-rewrite/spec.md` 与工单勾选、`PKGBUILD` depends（若移除 `qt6-base` 中 widgets 不可拆则说明；移除不再需要项）、`PKGBUILD pkgrel` 视需要递增。
- [ ] 工单收尾：`.scratch/qml-rewrite/issues/*` 填 `## Comments`（实现摘要、验证证据、遗留项），勾选完成；遗留问题（如愚人节名单复核、模组/整合包入口后续工单）单列。

## 说明

沿用仓库约定：`.scratch/` 工单、`docs/evidence/` 证据、`AGENTS.md` 分流标签（`ready-for-agent` 等）。
