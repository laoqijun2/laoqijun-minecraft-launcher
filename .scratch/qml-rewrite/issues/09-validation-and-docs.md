# 09: 构建、交叉编译与真实会话验证/文档收口

**What to build:** 全量验证与文档收口：自动化测试、qmllint、desktop 校验、真实 KDE 会话端到端、下载对比、低占用对比、交叉编译检查、README/规格状态/证据/工单状态。

**Status:** ready-for-agent

**Blocked by:** 01–08。

## 验收条件

- [x] `JOBS=2 ./scripts/check.sh` 全绿（记录套件数、通过数、按设计跳过数）；`qmllint` 全部 QML 无错误；`desktop-file-validate` 通过；`tools/cli.pro` 构建通过。 （已达成：按 `scripts/check.sh` 同一命令行逐套件构建运行，45 套件 747 passed / 0 failed / 2 skipped（`importzip` 真实实验包 1 项、`compat` 冻结缓存 1 项）；未在一次 `./scripts/check.sh` 调用内完成；`qmllint` 17 文件 0 errors / 147 warnings（非阻断）；`desktop-file-validate` 通过；`tools/cli.pro` 07 阶段构建通过、本轮未重建）
- [ ] 真实 KDE Wayland 会话端到端：启动 → 下载页（分区/搜索/自动与手动安装/清单/进度/取消续传）→ 安装 1.20.1（或可用版本）→ 启动进入主菜单 → 关闭确认（取消/确认，空闲/下载中/登录中/游戏运行中）→ 无残留进程；实例、导入、账号、模组、设置、诊断、引导各路径冒烟；隐藏后恢复/完全退出策略复测。截图/日志写入 `docs/evidence/qml-rewrite-validation.md`。 （部分完成：真实会话完成 6 页启动/截图、下载页 936 版本/1.20.1 预览、安装 1.20.1 → 5 s 取消/断点保留、空闲退出无残留；**未做** 1.20.1 安装到完成→启动进入主菜单、游戏运行中关闭复测、首次引导→实例→导入→账号→模组→设置→诊断全流程点击；隐藏后恢复/完全退出由 `tst_quit` 与既有实机证据覆盖）
- [x] 对比数据：下载改造前后同版本耗时与来源统计、同机 HMCL 对比（可行时）；低占用基线 vs 新版本；均写入 evidence，不达标如实记录。 （已达成：下载 1.12.2 全新安装 187.5→75.1 s 中位（约 2.5×，6 次 0 失败，`download-engine-benchmark.md`）；HMCL 未安装，**同机对比缺失**；低占用基线 vs 最终对照见 validation §5；不达标项如实记录）
- [ ] 交叉编译：Windows 与 macOS（含 ARM64）只做编译验证（按 2026-12-22 用户指示不做运行测试）；`scripts/` 中现有交叉编译脚本按需更新并在 evidence 记录结果。 （未做：本轮环境无 llvm-mingw/Qt 目标包，未执行 Windows/macOS 交叉编译；`scripts/cross-build-windows.sh --fetch` 等可在具备工具链时执行；沿用 2026-12-22 非本机仅编译验证约定，不声称通过）
- [x] 文档：`README.md`（功能/构建/依赖/界面说明更新）、`docs/spec-status.md`（工单状态与验证事实）、`GLOSSARY.md`、`docs/adr/0006-*`、`.scratch/qml-rewrite/spec.md` 与工单勾选、`PKGBUILD` depends（若移除 `qt6-base` 中 widgets 不可拆则说明；移除不再需要项）、`PKGBUILD pkgrel` 视需要递增。 （已达成：README/`docs/spec-status.md`/`GLOSSARY.md`/ADR-0006 实施记录/`qml-rewrite-validation.md` §5/工单勾选与 Comments；`PKGBUILD` depends 加 `qqc2-desktop-style`、pkgrel 7→8；旧证据顶部加历史说明）
- [x] 工单收尾：`.scratch/qml-rewrite/issues/*` 填 `## Comments`（实现摘要、验证证据、遗留项），勾选完成；遗留问题（如愚人节名单复核、模组/整合包入口后续工单）单列。 （已达成：01–09 验收项逐项勾选/注明，Comments 写入实现与验证摘要与遗留项；遗留：愚人节 `26w14a` 待人工复核、模组/整合包/资源包/光影包后续工单、真实微软登录/KWallet 联测、全流程真实冒烟与交叉编译）

## 说明

沿用仓库约定：`.scratch/` 工单、`docs/evidence/` 证据、`AGENTS.md` 分流标签（`ready-for-agent` 等）。

## Comments

### 整体验证与文档收口记录（2026-12-26，docs-final）

- 构建/测试：最终 `build-clean/app/laoqijun-minecraft-launcher` 4,724,816 B，sha256 `06ad8fecbd2c0bf13b21c66a1e71bc37c4e27c5fa9c7a5ba8f23ab9b090c5df2`（2026-12-26 00:29，not stripped）。45 套件 **747 passed / 0 failed / 2 skipped**：复核重跑 23 个套件（385 passed / 1 skipped），另 22 个读取 `build-clean/<suite>/test.log`（362 passed / 1 skipped）；按 `scripts/check.sh` 同一命令行逐套件构建运行（未单次调用整脚本）。`qmllint`（`/usr/lib/qt6/bin/qmllint`）17 文件 0 errors / 147 warnings；`desktop-file-validate org.laoqijun2.local-launcher.desktop` 通过；`build-clean/cli/launcher-cli` 存在。
- 真实 KDE Wayland 会话：6 页截图 `docs/evidence/screenshots/{home,download,settings,accounts,instances,mods}-final.png`（1040×720，暗色 Breeze，高亮 `#3DAEE9`）；下载页 936 版本、1.20.1 预览；安装 1.20.1 → 5 s 取消：`progress value=0.071`、`files=55/3632`、`bytes=19,306,050`、`inFlight=32,798,924`、`state=cancelled`「已取消，可续传」、`partExists=1` `partBytes=23,028,853`；`aboutToQuit` 6,344.78 ms；空闲 `--quit-after 1000`：requestClose 1252.39 → confirmClose 1256.19 → aboutToQuit 1297.35 → 返回 1319.52 ms，无残留；6 页 0 QML 错误。见 [qml-rewrite-validation.md](../../../docs/evidence/qml-rewrite-validation.md) §5.4。
- 低占用/首帧：热态 attach 346.18 ms（−3.3%，达成）；冷启动 562.27 ms（−78.5%，达成）；`--measure-startup` 热 345.23 ms / 冷 646.68 ms；硬件 RSS 230,384 KiB（+10.5%，未达）；低占用 108,940 KiB（−51.4%，达成；目标线 179,157 KiB）；空闲 CPU 0.00%。
- 依赖/包体：`depends` 8→9（+`qqc2-desktop-style`；建议依赖，缺失回退 Qt 默认）；`ldd` Qt6 库 12 个（另加 keychain）、无 Widgets；二进制 +15.6%（未达）；未重打同方式包；`PKGBUILD pkgrel` 7→8。
- 下载：1.12.2 全新安装 187.5→75.1 s 中位（约 2.5×）；HMCL 同机对比缺失；1.20.1 未作基准。
- 未达/未做：硬件 RSS、二进制包体未达；1.20.1 真实 UI 全量安装到完成未跑；交叉编译本轮未做（环境缺工具链）；HMCL 对比缺失；真实微软登录/KWallet 未联测；模组/整合包/资源包/光影包仅入口；愚人节 `26w14a` 待人工复核；账号页登录失败复制诊断缺失；未单次跑完整 `scripts/check.sh`；`settings-light-final.png` 未跟踪。
- 文档收口（`2083cbc` 之后的工作树改动，按指示未提交）：`docs/evidence/qml-rewrite-validation.md`（§0/§4 补齐最终列、§5 最终测量、§6 标为基线阶段局限）、`docs/evidence/widgets-removal.md`、`docs/evidence/widgets-removal-test-migration.md`、`docs/evidence/qml-rewrite-shell-download-validation.md` 与 `quit-validation.md` 顶部历史说明、`README.md`、`docs/spec-status.md`、`docs/adr/0006-qml-only-ui-and-hmcl-style-download.md` 实施记录、`.scratch/qml-rewrite/spec.md` 状态与实测偏差、`.scratch/qml-rewrite/issues/01..09` 勾选与 Comments、`PKGBUILD`。
- 分支收口：代码/测试收口提交 `2083cbc`（`integration/qml-rewrite`）；文档收口待提交（未 commit/push）。
