# 关闭确认与优雅退出验证记录（工单 01）

> **历史证据说明（2026-12-26）**：本文记录工单 01 当时的实现与验证；其中经典 Home 窗口、`classicWindowVisible`、`--measure-restore` 等已随工单 07 删除，`tst_mirror_auth` 的 4 passed / 1 failed 为当时并行改动期间的中间状态（最终 5 passed，0 failed）。最终口径见 `docs/evidence/qml-rewrite-validation.md` §5 与 `docs/evidence/widgets-removal.md`。

日期：2026-12-25；分支：`integration/qml-rewrite`；实现代理：quit-fix。
环境：Linux / KDE Wayland（`XDG_SESSION_TYPE=wayland`、`WAYLAND_DISPLAY=wayland-1`、`DISPLAY=:0`），Qt 6.12.1，6 逻辑核。
构建目录（独占，未使用共享 `build/`）：`build-quit/app`（应用）、`build-quit/<suite>`（测试）；make 使用 `-j2`。

## 1. 实现摘要

- 新增 `src/appcontroller.h/.cpp`：`requestClose()` 弹确认；`confirmClose()` 幂等（置退出中 → 全局取消钩子 + 全部任务取消回调 → ≤1.5 s 有界等待、分片 `processEvents` → 游戏运行则 `detach()` → 超时未结束走注入的强制退出兜底 → `quitRequested` + `QCoreApplication::quit()`）；`cancelClose()` 关闭确认、任务继续；`busySummary`/`quitDescription`/`canQuit`/`quitting`/`quitDialogVisible`/`confirmOnClose`/`classicWindowVisible` 暴露给 QML。
- 任务取消注册表：`registerCancelable(kind, label, cancel)` / `removeCancelable(id)`；kind 映射为「下载或安装 / 微软登录 / 启动准备 / 版本清单 / 模组前置库 / 就绪检查」。
- 窗口动作：`setMainWindow(QWindow*)` / `setClassicWindow(QWidget*)`；`showClassic()`/`hideClassic()` 切换时隐藏另一个窗口；窗口策略意图 `handleWindowIntent`：Keep 无动作、Hide 隐藏当前可见窗口并记住目标、Restore 恢复（退出中忽略）、Quit 直接走确认退出（先取消/等待/detach，再退出；不弹确认框）。
- 关闭时确认开关：默认开启；持久化到应用数据目录的 `quit.json`（`schema=1`、`confirmOnClose` 布尔值；缺失或损坏回到默认开启）。关闭后 `requestClose()` 直接走确认退出；QML 确认框不可用（QML 加载失败回落经典 Home、`--measure-startup/--measure-restore`）时同样直接退出。
- 取消接线：
  - 引导登录：`main.cpp` 的 worker 改用独立 `QThreadPool`（maxThreadCount=1）；开始登录登记 `auth` 任务，取消回调 `MicrosoftAuth::cancel()`；worker 结束排队注销。取消按钮不再阻塞界面线程等待。
  - `MicrosoftAuth`：`auth.h` 新增 `currentAuthCancelFlag()`；`auth.cpp` 在 `send()` 调用取数期间暴露本轮取消标志，取数中止/失败后统一映射为 `Cancelled`；`authfetch.cpp` 增加 100 ms 取消轮询 `reply->abort()`（环回回调原本已有 100 ms 取消轮询；设备码轮询 `waitWithCancel` 每 100 ms 检查取消）。
  - 版本清单取数：`catalogfetch.cpp` 在并行代理的取消令牌之外增加退出级取消 `cancelActiveCatalogFetch()`（由 `AppController` 全局取消钩子和 `aboutToQuit` 调用；40 ms 轮询 abort 在途请求，不再重试）。
  - 经典 Home：`Home::beginCheck`（就绪检查，取消回调 `watcher.cancel()`）、`Home::launchGame`（启动准备，取消回调 `cancelPendingLaunch()`）、`Home::refreshVersions`（版本清单，取消回调 `versionWatcher.cancel()`）、`Home::beginMicrosoftSignIn` 与静默刷新（取消回调 `microsoftAuth->cancel()`）登记/注销任务；登录、刷新与启动准备改用 Home 自有受管线程池（`new QThreadPool`，4 线程）；`Home::closeEvent` 在有注入关闭处理器时忽略默认关闭并转调 `AppController::requestClose()`；`Home::detachGame()`/`gameRunning()` 供 detach 与说明文案使用。
  - 退出清理：`main.cpp` 的 `aboutToQuit` 调用 `cancelActiveCatalogFetch()`、`g_onboardingAuth->cancel()`、`window.cancelBackgroundWorkAndWait(150)`、`onboardingPool.clear()+waitForDone(150)`、`QThreadPool::globalInstance()->clear()+waitForDone(150)`；任一未排空则 `fflush` 后 `std::_Exit(0)`；排空后 `qmlEngine.reset()` 释放 QML 窗口/引擎。
  - 兜底：`confirmClose()` 等待 1.5 s 后仍有任务未注销 → 已 detach 游戏 → 调用 `main` 注入的强制退出处理器（打印时点、`fflush(nullptr)`、`std::_Exit(0)`），避免旧 `CatalogDialog` 安装等不可取消任务停留在全局线程池时，`QThreadPool` 析构无限等待。
- QML：新增 `qml/QuitConfirmDialog.qml`（`QQC2.Dialog`，`anchors.centerIn: QQC2.Overlay.overlay`；标题「退出启动器」；说明绑定 `app.quitDescription`；「取消」标准按钮；「退出启动器」按钮用 `Kirigami.Theme.negativeBackgroundColor`/`negativeTextColor` 自定义背景与文字实现 destructive 风格，无写死颜色；`onClosed` 同步 `cancelClose()` 以防 Esc 关闭后状态不一致）；`Main.qml` 增加 `appController` 属性（`typeof app` 判空，兼容只加载外壳的测试）、`onClosing` 拦截并调用 `requestClose()`、挂载 `QuitConfirmDialog`；`qml.qrc` 加入新文件。
- `--quit-after <ms>`（也支持 `--quit-after=<ms>`）：到点调用 `requestClose()` 后自动 `confirmClose()`，打印 requestClose / confirmClose / aboutToQuit / confirmClose returned 时点。
- 仅验证用环境变量：`LAUNCHER_VERIFY_SIGNIN=1`（启动即发起引导登录）、`LAUNCHER_VERIFY_AUTH_NO_BROWSER=1`（不打开系统浏览器）、`LAUNCHER_MS_CLIENT_ID=<假 id>`（让登录进入环回回调等待，不访问网络）。

## 2. 自动化测试

命令（均使用独占 `build-quit/`）：

```sh
qmake6 -o build-quit/quit/Makefile tests/quit.pro && make -C build-quit/quit -j2
QT_QPA_PLATFORM=offscreen ./build-quit/quit/tst_quit -silent
```

| 套件 | 结果 | 说明 |
| --- | --- | --- |
| `tst_quit`（新增） | 16 passed / 0 failed（2558 ms） | 覆盖：requestClose 只弹确认不退出；cancelClose 任务继续；busySummary/quitDescription 随任务注册/注销与游戏运行状态变化；confirmClose 取消回调→detach→quitRequested 顺序与幂等；协作式任务等待至注销（约 120 ms，<1.5 s）；阻塞线程被取消后 <1 s 完成；永不注销任务等待 1.5 s 后命中强制退出兜底（断言 1.3–2.2 s）；窗口切换只保留一个可见顶层窗口、策略 Hide/Restore 生效、退出中 Restore/showClassic 被忽略；策略 Quit 先 detach 再退出且不弹框；关闭确认开关读写 `quit.json`（含嵌套目录创建、损坏文件回落默认）与关闭后 requestClose 直接退出；QML 确认框不可用时直接退出；退出中新登记任务立即取消；浏览器环回等待登录被关闭确认取消并分类 `Cancelled`；设备码轮询（1 s 间隔）取消后 <1.2 s 结束并分类 `Cancelled`；加载真实 `Main.qml` + `QuitConfirmDialog.qml`：窗口关闭被 `onClosing` 拦截、对话框说明含「下载或安装（1.20.1）/已下载的部分会保留」、按钮文案正确、点取消保留任务与窗口、点「退出启动器」取消任务+detach+退出、退出中关闭窗口被接受；关闭确认开关关闭时 `onClosing` 同步进入确认退出（不弹框、取消任务、detach、退出）。 |
| `tst_home`（ui） | 79 passed / 0 failed（25455 ms） | 既有断言全部通过；`closingHomeDuringBlockedLaunchPreparationKeepsOldContent` 验证关闭/销毁 Home 不等待被阻塞的启动准备（Home 自有线程池仅在空闲时释放）；新增 `closeGoesToHandlerWithoutHidingWindowWhenInjected` 验证注入关闭处理器后点窗口关闭不隐藏窗口而走统一确认流程，未注入时保持默认关闭。 |
| `tst_qmlshell` | 10 passed / 0 failed（2440 ms） | 未修改该套件；`Main.qml` 通过 `typeof app` 判空保持旧测试通过。 |
| `tst_homecontroller` | 6 passed / 0 failed | 未修改该套件。 |
| `tst_window` | 13 passed / 0 failed | `WindowPolicy` 语义未改。 |
| `tst_auth` | 28 passed / 0 failed | 登录流程 / 取消 / 失败分类回归通过。 |
| `tst_authloopback` | 4 passed / 0 failed | 环回回调与真实取数回归通过。 |
| `tst_isolation` | 5 passed / 0 failed | 链接 `home.cpp` 的既有套件通过。 |

构建命令示例：`qmake6 -o build-quit/<suite>/Makefile tests/<suite>.pro && make -C build-quit/<suite> -j2`。

## 3. 真实进程退出验证

运行方式：每次运行使用隔离的临时 `HOME`/`XDG_DATA_HOME`/`XDG_CONFIG_HOME`/`XDG_CACHE_HOME`，避免读写玩家真实数据；`wall_ms` 为 shell 计时（进程启动→进程结束），`shutdown_after_requestClose_ms = wall_ms - requestClose 时点`，因此不含启动耗时。每次运行后检查 `ps` 无 `laoqijun-minecraft-launcher` 残留（均 `residual=none`）。

```sh
# 例：offscreen 空闲
TMP=$(mktemp -d); cd build-quit/app
HOME=$TMP XDG_DATA_HOME=$TMP/share XDG_CONFIG_HOME=$TMP/config XDG_CACHE_HOME=$TMP/cache \
  QT_QPA_PLATFORM=offscreen ./laoqijun-minecraft-launcher --quit-after 1000

# 例：登录等待中（环回回调等待，不打开浏览器、不联网）
TMP=$(mktemp -d); cd build-quit/app
HOME=$TMP XDG_DATA_HOME=$TMP/share XDG_CONFIG_HOME=$TMP/config XDG_CACHE_HOME=$TMP/cache \
  QT_QPA_PLATFORM=offscreen LAUNCHER_VERIFY_SIGNIN=1 LAUNCHER_VERIFY_AUTH_NO_BROWSER=1 \
  LAUNCHER_MS_CLIENT_ID=00000000-0000-0000-0000-000000000000 \
  ./laoqijun-minecraft-launcher --quit-after 1800
```

| 场景 | 平台 | requestClose 时点 | confirmClose→aboutToQuit | wall_ms | 退出耗时（requestClose→进程结束） | 残留 |
| --- | --- | --- | --- | --- | --- | --- |
| 空闲，`--quit-after 1000`（第 1 次） | offscreen | 18631.79 ms | 0.11 ms | 18739 | 107.2 ms | 无 |
| 空闲，`--quit-after 1000`（第 2 次） | offscreen | 3289.22 ms | 0.16 ms | 3376 | 86.8 ms | 无 |
| 引导登录等待中，`--quit-after 1800` | offscreen | 3414.98 ms | 41.1 ms | 3558 | 143.0 ms | 无 |
| 空闲，`--quit-after 1000`（第 1 次） | 真实 KDE Wayland | 18747.62 ms | 0.26 ms | 19018 | 270.4 ms | 无 |
| 空闲，`--quit-after 1000`（第 2 次） | 真实 KDE Wayland | 3357.29 ms | 0.09 ms | 3480 | 122.7 ms | 无 |
| 引导登录等待中，`--quit-after 1800` | 真实 KDE Wayland | 18467.80 ms | 132.4 ms | 18715 | 247.2 ms | 无 |

说明：

- 所有场景退出耗时均 < 1.5 s（最慢 270.4 ms，为真实 Wayland 首次运行的冷启动收尾）。登录等待中的退出耗时包含环回回调取消轮询（≤100 ms）与 worker 收尾。
- 登录等待中的两次运行，`diagnostics.log` 均记录到先进入等待、再以取消收尾：
  - offscreen：`19:57:29 | auth | 正在等待系统浏览器完成微软登录…` → `19:57:30 | auth | 引导登录未完成：2`（2 = `MicrosoftAuthFailure::Cancelled`）。
  - Wayland：`19:58:25 | auth | 正在等待系统浏览器完成微软登录…` → `19:58:27 | auth | 引导登录未完成：2`。
- 隔离 HOME 首次运行启动阶段包含下载源探测，启动时长在 0.2–18 s 间波动（第 1 次 offscreen 18.6 s、第 1 次 Wayland 18.7 s），与退出流程无关，故退出耗时按 `requestClose` 时点计算；同时给出 wall_ms 供核对。

### `--quit-after 0`（立即触发）

| 运行 | requestClose 时点 | wall_ms | 退出耗时 | 残留 |
| --- | --- | --- | --- | --- |
| 第 1 次 | 2290.42 ms | 2352 | 61.6 ms | 无 |
| 第 2 次 | 234.62 ms | 278 | 43.4 ms | 无 |

### `--measure-startup` 保持可用

- offscreen：`offscreen first interactive paint: 97.50 ms`，`quit: aboutToQuit at 103.68 ms`，退出码 0。
- 真实 KDE Wayland：`wayland first interactive paint: 322.27 ms`，`quit: aboutToQuit at 333.33 ms`，退出码 0。

## 4. 未完成 / 风险 / 待集成

1. **旧 `CatalogDialog` 安装/下载取消未接线**：`CatalogDialog` 仍以旧的 `InstallRequest` 调用，未注册取消令牌。确认退出时若存在未取消的旧安装/下载任务：`confirmClose()` 的注册表为空而立即返回，`aboutToQuit` 对全局线程池 `clear()` + 150 ms 有界等待，仍未排空则 `fflush(nullptr)` + `std::_Exit(0)` 强制退出（不等待线程池析构）。风险：强制退出不执行对象析构，任务自身的收尾（如 `.part.meta` 落盘）若尚未完成可能丢失本次进度；`QFile` 写入通常直写内核页缓存，`QSaveFile` 为原子提交，但极端情况下最后一次进度记录可能缺失；由集成阶段把 `DownloadController`/新 `InstallRequest::cancel` 接入 `AppController` 后消除。待集成项：把 `DownloadController` 的安装/下载任务用 `registerCancelable("download", label, [cancel]{ ... })` 登记，并依赖并行代理提供的 `DownloadCancel` 与 `InstallResult::cancelled`。
2. **Home 的模组前置库查询/下载未单独接线**：`addModsToInstance` 走独立对话框/流程，本次未接入取消注册表；未注册任务同样落入上面的 1.5 s 兜底与 `aboutToQuit` 有界清理。
3. **就绪检查**：`checkLocalGame()` 在 `readiness.cpp` 的全局池执行且不检查取消（该文件不在本工单可改范围），取消回调只做 `watcher.cancel()`；若检查在退出时仍在运行，注册表等待到 1.5 s 后走强制退出兜底（已验证兜底逻辑，未在真实大目录上单独计时）。启动准备与登录已可通过取消令牌/中止请求及时结束。
4. **`tst_mirror_auth` 当前 4 passed / 1 failed（非本工单改动引起）**：`mirrorFallbackCorruptFileAndOnlineLaunch` 的 `catalogUrls` 出现 `https://launchermeta.mojang.com/v1/products/java-runtime/.../all.json`，而该测试的 `downloadHosts` 白名单未包含此主机。该请求来自并行下载/安装代理期间修改的 `src/install.cpp`/`src/install.h`（新增 Java 运行时清单预取）与 `src/java.cpp`；`tests/tst_mirror_auth.cpp` 不在本工单允许改动范围，未修改。需由下载/安装集成阶段更新白名单或预取行为后复跑。
5. **`Home` 的受管线程池在窗口销毁时若仍有被阻塞任务会被有意泄漏**（与 `GameLauncher::detach` 相同的策略）：仅发生在窗口先于任务结束时（例如测试里被闸门挡住的启动准备）；生产退出路径由 `aboutToQuit` 的 `cancelBackgroundWorkAndWait(150)` 排空，未排空则强制退出，不泄漏到进程外。
6. **`catalogfetch.cpp` 并行改动**：该文件同时被下载代理修改（元数据取消令牌/共享 QNAM）。本工单在其基础上追加了退出级取消 `cancelActiveCatalogFetch()`；集成时需确认两者并存（当前均已保留，`tst_quit` 与真实进程验证通过）。
7. **`tst_home` / `tst_isolation` / `tst_mirror_auth` 与并行代理共用**：`tst_home` 79 passed 的运行对应 20:05 左右的源码状态；此后并行代理继续修改 `install.cpp`/`java.cpp` 等，最终集成需重跑全部套件。
8. **未在真实 KDE 会话自动化验证“关闭确认弹窗可见/按钮点击”**：真实进程验证通过 `--quit-after` 走同一个 `requestClose()`→`confirmClose()` 路径（初始会显示确认框后立即确认）；对话框可见性、说明文案、取消/确认按钮点击与 `onClosing` 拦截由 `tst_quit` 的 QML 集成测试（offscreen 加载真实 `Main.qml` + `QuitConfirmDialog.qml`）覆盖。

## 5. 改动文件清单（本工单）

- 新增：`src/appcontroller.h`、`src/appcontroller.cpp`、`qml/QuitConfirmDialog.qml`、`tests/tst_quit.cpp`、`tests/quit.pro`、`docs/evidence/quit-validation.md`。
- 修改：`src/main.cpp`、`src/home.h`、`src/home.cpp`、`src/auth.h`、`src/auth.cpp`、`src/authfetch.cpp`、`src/catalogfetch.cpp`、`qml/Main.qml`、`qml/qml.qrc`、`launcher.pro`、`scripts/check.sh`（新增 `quit` 套件行）、`tests/tst_home.cpp`（新增 1 个关闭处理器断言，其余未动）。
- 为解除共享构建阻塞对并行代理文件做过最小改动并已被其后续版本吸收：`src/download.h`（`DownloadResume::rateLimitKBps` 重复声明清理）、`src/downloadfetch.cpp`（`lastModified`/`userInfo` 空判断与 `userCancelled` lambda 声明）。当前 `git diff` 中这两个文件的剩余改动均属下载引擎重写，不是本工单内容。

