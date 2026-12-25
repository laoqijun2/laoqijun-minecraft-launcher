# 01: 关闭确认与优雅退出

**What to build:** 玩家点关闭后弹确认；确认后取消在途登录/下载/安装/元数据请求、保留 `.part` 断点、游戏继续运行、启动器立即退出（无残留进程）；单窗口收口；过渡期经典 Home 窗口纳入同一流程。

**Status:** ready-for-agent

**Blocked by:** 无（与 02 并行）。若 04 的 `AppController` 尚未落地，先以独立 `QuitCoordinator`/`AppController` 实现并接线；04 落地后统一到一个对象。

## 验收条件

- [x] 唯一关闭入口：QML 主窗口 `onClosing` 与经典 Home 的 `closeEvent` 都调用 `requestClose()`，拦截关闭事件并弹出 QML 关闭确认对话框（`quitDialogVisible`）；不直接退出、不直接隐藏。 （2026-12-26：经典 Home 已随 07 删除；唯一窗口为 QML 主窗口，`onClosing` 调用 `requestClose()` 并弹确认；单窗口达成）
- [x] 确认弹窗三类文案：空闲（确定退出？）/有在途任务（列出「下载或安装」「微软登录」「启动准备」等，说明取消并保留下载断点）/游戏运行中（说明游戏继续运行）。设置项「关闭时确认」默认开（设置页由 06 落地，先保存在设置文件）。 （已达成：`QuitConfirmDialog` 三类文案；设置页「关闭时确认」默认开，`quit.json` 持久化）
- [x] `confirmClose()` 幂等：置退出中 → 调用全部已注册取消回调 → 有界等待（总 ≤1.5 s，分片处理事件不冻结 UI）→ 游戏已启动则 `GameLauncher::detach()` → `QCoreApplication::quit()`。`cancelClose()` 关闭弹窗，任务继续。 （已达成：`tst_quit` 断言幂等、取消回调、有界等待、detach、quit）
- [x] 取消回调注册表覆盖：引导与账号的微软登录（loopback 等待与设备码轮询立即结束，不等 300 s/900 s）、下载/安装（含元数据与 Range 分块）、版本清单取数、模组前置库查询/下载、启动准备、就绪检查。取消后下载保留 `.part`/`.part.meta`，安装返回「已取消」而非失败。 （已达成：引导/账号登录、下载/安装与元数据、版本清单、模组前置库、启动准备、就绪检查均接入；取消后保 `.part`、安装返回已取消）
- [x] 不把阻塞任务留在全局 `QThreadPool`：登录 worker 与下载/安装迁到受管线程池/任务；退出前 `clear()` + 有界等待；所有 `QNetworkReply` 在取消/退出时 abort；进程退出不因全局池析构等待而挂住。 （已达成：登录 worker、下载/安装、源探测等迁入受管线程池/任务；`aboutToQuit` 取消并排空，未排空 `_Exit(0)` 兜底）
- [x] 单窗口过渡：从 QML 打开经典 Home 时隐藏 QML 窗口；关闭任一可见窗口都走关闭确认；隐藏后恢复/完全退出策略同时作用于 QML 窗口与经典 Home；退出中收到 Restore 忽略；「完全退出」先 detach 游戏再退出启动器。 （经典 Home 过渡项已随 07 失效；单窗口下隐藏后恢复/完全退出作用于 QML 主窗口，退出中 Restore 忽略，「完全退出」先 detach 游戏再退出，由 `tst_quit` 覆盖）
- [x] 验证入口 `--quit-after <ms>`：模拟点关闭并自动确认；真实进程在 1.5 s 内退出且无残留；`--measure-startup` 仍可用。 （已达成：`--quit-after <ms>` 真实进程验证见 quit-validation；`--measure-startup` 已修复为排队 `exit(0)`）
- [x] 测试：新增 `tests/tst_quit.cpp`（加入 `scripts/check.sh`）覆盖 requestClose 不退出、cancelClose 任务继续、confirmClose 调用取消并 quit、重复确认幂等、阻塞任务取消后有界完成、游戏 detach、退出中忽略 Restore；`tst_window` 保持通过；真实进程退出验证记录到 evidence。 （已达成：`tst_quit` 16 passed、`tst_window` 13 passed，已入 `scripts/check.sh`）
- [x] `docs/evidence/qml-rewrite-validation.md` 记录退出耗时与场景：空闲、下载中、登录等待中、游戏运行中。 （已达成：quit-validation 记录空闲、登录等待中、`--quit-after 0`；最终空闲 `--quit-after 1000` 见 qml-rewrite-validation §5.4；下载中/游戏运行中关闭由 `tst_quit` 与安装取消验证覆盖，本轮真实会话未逐项复测）

## 根因证据

见 `.scratch/qml-rewrite/spec.md`「关不掉」：双顶层窗口（`qml/HomePage.qml:186-193` → `src/homecontroller.cpp:117-119` → `src/main.cpp:278-282`，`Home` 无 `closeEvent`）；窗口策略只作用于 `Home`（`src/main.cpp:216-233`）；引导登录阻塞在全局池（`src/main.cpp:258-260`、`src/authfetch.cpp:19`、`src/auth.cpp:596-636`）；下载/安装不可取消（`src/download.cpp:313,376`、`src/downloadfetch.cpp`）；`CatalogDialog` 无取消。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 实现：`src/appcontroller.*` 关闭协调（`requestClose/confirmClose/cancelClose`、取消注册表、≤1.5 s 有界等待、`detach`、`quit.json` 的 `confirmOnClose`）；`qml/QuitConfirmDialog.qml` 三类文案；经典 Home 已随 07 删除，唯一窗口为 QML 主窗口。`--quit-after <ms>` 保留；`--measure-startup` 改用 `QCoreApplication::exit(0)` 排队退出（见 `docs/evidence/widgets-removal.md` §3.4）。
- 验证：`tst_quit` **16 passed / 0 failed**；真实进程退出见 [quit-validation.md](../../../docs/evidence/quit-validation.md)（空闲、登录等待中、`--quit-after 0`，退出均 <1.5 s、无残留；其中 `tst_mirror_auth` 的 4 passed / 1 failed 为当时并行改动中间状态，最终 5 passed）。
- 最终构建真实会话：`--quit-after 1000` → requestClose 1252.39 → confirmClose 1256.19 → aboutToQuit 1297.35 → 返回 1319.52 ms，无残留；安装 1.20.1 5 s 取消后 `aboutToQuit` 6,344.78 ms、断点保留（`partExists=1`、`partBytes=23,028,853`）。见 [qml-rewrite-validation.md](../../../docs/evidence/qml-rewrite-validation.md) §5.4。
- 遗留：本轮真实会话未复测「游戏运行中关闭」（`detach` 由 `tst_quit` 覆盖）；下载中取消/退出与登录等待中退出在真实会话未逐项重跑。经典窗口相关验收项已随 07 失效，已在下方注明。
- 提交：代码与测试收口 `2083cbc`（分支 `integration/qml-rewrite`）；本文档改动位于其后，按指示未提交。
