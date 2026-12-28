# 集成分支最终验证（工单 06）

**日期**：2026-12-25 · **分支**：`ticket/06-final-validation`（基于 `integration/kde-onboarding` `d7e0b27`；含 1 个实测发现的下载接缝修复，见下）；§3.2 与 §5–§6 已按 `review-fixes` 复审后的并发 Range 实现与实测数据更新。
**环境**：CachyOS Linux x86_64，Qt 6.12.1，GCC 16.2.1，真实 KDE Plasma 6.8.4 Wayland 会话（`Type=wayland`、`Desktop=KDE`、`WAYLAND_DISPLAY=wayland-1`、未设置 `QT_QPA_PLATFORM=offscreen` 与 `QT_QPA_PLATFORMTHEME`）。

## 1. 全量构建与自动化测试

```sh
cd .worktrees/review-fixes
JOBS=4 scripts/check.sh
```

结果（复审修复后最终一次干净运行）：**34 套 QtTest 全部通过，668 passed / 0 failed / 2 skipped**（较工单 06 的 662 项新增 6 项复审回归测试）。

两处按设计跳过：
- `ImportZipTests::realExperimentalZipRun()`：未指定 `LAUNCHER_REAL_EXPERIMENTAL_ZIP`（真实实验版包）。
- `CompatTests::officialCacheSweepWhenAvailable()`：本工作树无 `build/spec-evidence/full-catalog` 冻结缓存。

稳定性说明：4 次完整 `check.sh` 中有 2 次在 `HomeTests::windowPreferenceDefaultsToKeepAndIsRemembered` 调用 `QTest::qWaitForWindowExposed(QWidget*)` 时出现 `*** stack smashing detected ***`（SIGABRT，回溯到 `/usr/lib/libQt6Widgets.so.6` 的 `__stack_chk_fail`）。复审期间在 `review-fixes` 上亦偶发同一位置的栈保护/段错误；改为 `QTRY_VERIFY_WITH_TIMEOUT(home.isVisible())` 反而稳定触发段错误，故已恢复原始 `qWaitForWindowExposed` 调用。最终完整 `check.sh` 以 0 失败通过；判为系统 Qt6/GCC 16 栈保护在该 offscreen 调用上的偶发问题，非分支逻辑失败，如实记录。

`qmake6 launcher.pro && make` 与 `tools/cli.pro` 随 `check.sh` 一同通过。`/usr/lib/qt6/bin/qmllint qml/*.qml qml/pages/*.qml` 退出码 0（有 unqualified access 警告）；系统 `/usr/bin/qmllint` 为旧版 1.0，对 Qt 6 语法返回 255，不可用。`desktop-file-validate org.laoqijun2.local-launcher.desktop` 退出码 0。

## 2. 真实 KDE Wayland 会话验证

隔离方式：临时 `HOME`，只读复制 `~/.config/kdeglobals` 与 `~/.config/kdedefaults/kdeglobals` 到临时目录，设置 `XDG_CONFIG_HOME`/`XDG_CONFIG_DIRS`/`XDG_DATA_HOME`/`XDG_CACHE_HOME` 指向该目录；不写用户真实配置。

### 2.1 启动耗时（`--measure-startup`）

`StartupMeasure` 输出 `wayland first interactive paint`，确认在真实 Wayland 合成器上绘制：

| 场景 | 首帧（ms） |
| --- | --- |
| 全新临时 HOME 冷启动 | 479.98 |
| 同 HOME 第 2–5 次 | 170.50 / 154.52 / 135.78 / 133.26 |
| 稳定后 5 连测 | 128.36 / 128.03 / 124.79 / 125.22 / 123.83（中位数 **125.22**） |
| 最终构建后 3 连测（含一次重建后的冷缓存） | 312.64 / 138.07 / 124.37 |

全部 `exit=0`、无超时或阻塞；与工单 02 基线（7 连测中位 127.39 ms）一致。

### 2.2 BreezeDark 主题、XDG 应用 ID 与 QML 外壳

真实 KDE 会话下运行链接 `src/theme.cpp` 与 QML 资源的探针（`build/evidence-tmp/kde_qml_probe.cpp`，临时目录，未纳入仓库）：

```text
platform=wayland style=breeze desktopFileName=org.laoqijun2.local-launcher
colorScheme=Breeze Dark dark=1 iconTheme=breeze-dark font=Noto Sans,10,-1,0,400,0,0,0,0,0,0,0,0,0,0,1,,0,0
palette Window=#202326 WindowText=#fcfcfc Base=#141618 Text=#fcfcfc Button=#292c30 Highlight=#3daee9
homePage=homePage statusLabel=尚无游戏实例，可在经典界面中安装或导入；Java Java 27.0.1.1（x86_64，本机 Java)；当前身份：未选择（离线账号）；下载源：自动（首选官方源） · 代理：跟随系统。
wizardPage=onboardingPage stepCount=4
```

- 真实启动器进程（`./build/app/local-launcher`）在全新临时 HOME（无 `setup.json`）下运行 8 s 仅因 `timeout` 退出（`exit=124`），stdout/stderr 为空，无 Qt/QML 报错；写入 `setup.json`（`completed=true` 与有效 `javaPath`）后再次运行 8 s，同样无任何 Qt/QML 报错。
- 探针确认 `qrc:/Main.qml` 在真实 KDE 下实际加载了 Kirigami `homePage` 与 `onboardingPage`（4 步向导），而非回落到 Widgets。
- `.desktop`：`desktop-file-validate org.laoqijun2.local-launcher.desktop` 退出码 0，无输出；`StartupWMClass`、文件名与 `desktopFileName()` 均为 `org.laoqijun2.local-launcher`。未安装到 `/usr/share/applications/`（未修改系统目录）。

**未覆盖**：向导 5 个步骤的完整人工点击流程、非 BreezeDark 浅色主题、X11 会话、Wayland 截图（环境无 `grim`/`spectacle`）。

## 3. 真实网络验证

### 3.1 镜像测速缓存与首选来源

真实启动器在临时 HOME 下首次启动即调用 `choosePreferredSource()` 并写入 `<XDG_DATA_HOME>/Local Launcher/mirror-probe.json`（schema 1）。独立探针调用 `probeMirrorSources()` / `saveMirrorProbeCache()` / `loadMirrorProbeCache()` / `choosePreferredSource()`：

- 运行 A：`probe official ok=1 665 ms`、`bmclapi ok=1 1462 ms` → `chosenPreferred=official`；缓存文件 `{"results":[{"elapsedMs":653,"ok":true,"source":"official"},{"elapsedMs":1136,"ok":true,"source":"bmclapi"}],"schema":1,...}`；QML 首页状态显示「下载源：自动（首选官方源）」。
- 运行 B：`probe official ok=1 736 ms`、`bmclapi ok=0 7999 ms`（超时）→ `chosenPreferred=official`，缓存正确记录失败项并过滤掉不可用来源。

注意：决策时记录的「本机 BMCLAPI 更快」在本次实测网络下不成立，自动测速正确选择了官方源。

### 3.2 ≥8 MB 文件真实 Range 分块下载

使用 `httpDownloadFetch()` + `downloadFiles()` 下载 Minecraft 1.20.1 官方客户端（23,028,853 B，SHA1 `0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838`，来自 `piston-meta.mojang.com` 版本描述；`curl -I` 确认服务端支持 `206` 与 `Content-Range`）。

**实测发现并修复的一处真实缺陷**：`src/downloadfetch.cpp` 原以 `offset > 0 && status == 206` 判定 `response.partial`，导致分块模式第 1 块（`rangeStart=0, offset=0`）即使收到 `206` 也被判为非分块响应，`fetchChunked()` 立即降级为单连接；单元测试因注入自己的 fetch 未暴露此问题。修复为 `!range.isEmpty() && status == 206`：

- 修复前（单连接串行分块实现）：`requests=2 ranged=1 partialOk=0`，首个分块返回 206 但降级，随后单连接全量下载；23,028,853 B SHA1 校验通过，耗时 3058 ms。
- 修复响应判定后但 `fetchChunked()` 仍串行遍历区间：`requests=3 ranged=3 partialOk=3 fullOk=0`，三个 206 Range 区间并发写入同一 `.part` 的说法**不成立**（实际逐块串行），`fileMatches=1`、`fileSize=23028853`、`partExists=0`、`metaExists=0`，耗时 4020 ms。
- **复审修复（`review-fixes` 分支）**：`fetchChunked()` 改为有界并发（局部 `QThreadPool` + `QtConcurrent::run`，最多 `options.chunkCount` 路并发请求，`QMutex` 串行化 `.part.meta` 区间更新）；重跑同一真实文件得到 `requests=3 ranged=3 partialOk=3 fullOk=0 maxInFlight=3`，三个 206 Range 区间 `0–7676284`、`7676285–15352570`、`15352570–23028853` 真正并发写入同一 `.part`，`fileMatches=1`、`fileSize=23028853`、`partExists=0`、`metaExists=0`，耗时 **2010.67 ms**；同链路单连接对照（`chunked=false`）1 次 200 全量响应，SHA1 一致，耗时 **1527.14 ms**。

链路吞吐结论：本次连接下 3 路并发分块（2010.67 ms）仍慢于单连接（1527.14 ms），**不声称实测提速**；仅确认 ≥8 MB 多连接 Range 并发分块与最终 SHA1 校验在真实网络上正确工作。429 退避降级与自定义代理（HTTP/SOCKS5）仅在 `tst_chunked` / `tst_download` / `tst_downloadsupport` 注入接缝下验证，未搭建真实 429 或代理服务端实测。

## 4. 密钥与凭据卫生

在主检出目录执行：

```sh
ID=$(grep -o '[0-9a-f]\{8\}-[0-9a-f]\{4\}-[0-9a-f]\{4\}-[0-9a-f]\{4\}-[0-9a-f]\{12\}' src/auth_local.h)
git grep -n "$ID"            # (none)
git log --all -S "$ID"       # (none)
git check-ignore -v src/auth_local.h   # .gitignore:6:/src/auth_local.h
stat -c '%a %n' src/auth_local.h       # 600
git status --short           # ?? .worktrees/
git grep -nE 'eyJ[A-Za-z0-9_-]{20,}|Bearer [A-Za-z0-9._-]{20,}|https?://[^/@ ]+:[^/@ ]+@'
# 仅命中 tests/tst_launch.cpp 中虚构的测试凭据（fictional-bearer-six 等）
```

Client ID 仅存在于主检出的被忽略文件 `src/auth_local.h`（0600）；工作树不含该文件（未跟踪），公开仓库、提交历史与全部 `git diff` 均不含 Client ID、令牌或代理密码。

## 5. 工单 01–05 验收框与未验证项

复审（`review-fixes`）后，工单 01 的「元数据并行预取」验收框改为 `[ ]`：`downloadMetadataBatch` 作为有界并发接缝已覆盖单元测试并接入四类元数据的单项瞬时重试，但生产调用点均为单项批次或存在 URL 先后依赖，尚未接入 concurrency > 1 的真实多 URL 调用点。工单 02 补齐 `org.laoqijun2.local-launcher.svg` 图标资源、`art.qrc` 与 `launcher.pro` 安装规则；工单 05 补齐 `setup.json` 的 `schema: 2` 与条件页（Java/外观/下载页按配置缺失显示）。其余 01–05 验收框为 `[x]`。

本工单 06 的 4 个验收框中：
- `[x]` `qmake6 launcher.pro && make` 与 `scripts/check.sh`（含全部 QtTest）。
- `[x]` `git status` / `git diff` 不含 Client ID、令牌或代理凭据。
- `[x]` 真实 KDE Wayland 会话中验证主题跟随、`.desktop` 文件校验（`desktop-file-validate` 通过，未安装到系统目录）、启动耗时与首次运行引导 QML 加载无报错（5 页完整人工点击流程未做）。
- `[ ]` 真实验证下载提速（含 ≥8 MB 文件分块、429 降级、代理）与登录持久化；未验证项如实记录。仅 ≥8 MB 分块在真实网络验证通过，且本次链路未测得提速；429 降级与代理仅单元测试；真实微软账号持久化登录未验证（需白名单获批应用 + 账号持有人授权的测试账号 + 交互式浏览器）。

其余未验证：真实 Microsoft OAuth 登录与多账号/静默刷新/QtKeychain 持久化、真实 KWallet 集成、首次运行引导完整人工点击流程、真实 429 与代理服务端、非 BreezeDark 主题、X11/Windows/macOS 平台。

## 6. 复审修复补充证据（`review-fixes` 分支）

复审基于 `main`（`2cbbce7`）视角核对 `integration/kde-onboarding`（`09d7724`），在 `.worktrees/review-fixes` 修复并复测：

- **流式错误正文**：`src/downloadfetch.cpp` 仅对 2xx（分块模式限 206）打开 `.part` 流；错误状态或超过 1 GiB 响应丢弃正文并回滚本响应写入的字节。`tst_download::streamingErrorBodyDoesNotCorruptPartResume()` 通过本机回环 HTTP 服务脚本返回 429 错误正文再返回 206，验证重试 Range 仍为原断点、最终文件 SHA1 与清单一致。
- **静默刷新失败**：`src/home.cpp` 保留所选微软账号并标记「需重新登录」，阻止以离线身份启动；`tst_home::microsoftRefreshFailureKeepsMicrosoftAccountSelected()` 验证账号下拉框保持 `msa:` 项且显示「需重新登录」，玩家名仍为微软档案名。
- **引导登录线程亲和与持久化**：`src/main.cpp` 经 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` + `QPointer` 回写 GUI 线程；`OnboardingController::setLoggedIn()` 持久化到 `setup.json`，`tst_qmlshell` 验证 FinishPage 摘要与文件内容。
- **并发 Range 分块**：`src/download.cpp::fetchChunked()` 有界并发；`tst_chunked::rangeRequestsRunConcurrentlyAndVerifyChecksum()` 断言 `maxInFlight > 1`、3 路请求与最终 SHA1；真实网络实测见 §3.2。
- **构建与代理**：`src/authfetch.cpp` 应用 `effectiveProxyConfig()`；`launcher.pro` 与测试工程按 `pkg-config` / 头文件存在性条件链接 Qt6Keychain 与 libcrypto，`src/credentials.cpp` 以 `__has_include` 降级；`httpFetch()` 降为 2 次尝试；修复 `src/catalogdialog.cpp` 两处无效 QSS（`font-size:12px);` / `13px);`）。
- **外观与条件页**：`kde_theme::applyAppearanceOverride()` 处理 `setup.json` 的 `dark`/`light`（KDE 平台主题固定 `styleHints()->colorScheme()`，故同步调整 `QPalette`），`system` 保持默认；`setup.json` 写入 `schema: 2`，`tst_qmlshell` 覆盖条件页与外观覆盖。
- **文档与工单**：ADR-0005 记录本机未跟踪 Client ID 与 ADR-0003 公开分发前提的冲突；工单 36 恢复 `needs-info` 并删除未实测的设备码/白名单声明；工单 01/04/06 实施记录移入 `## Comments`；README 与 spec 术语、测试套件数与依赖说明已更新。
