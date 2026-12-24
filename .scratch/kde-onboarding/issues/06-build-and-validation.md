# 06: 构建与验证

**What to build:** 全量构建、运行测试套件，并做真实桌面与网络验证。

**Status:** ready-for-agent

## 验收条件

- [x] `qmake6 launcher.pro && make` 通过；`scripts/check.sh` 通过（含全部 QtTest）。
- [x] 核对 `git status` 与 `git diff`：公开仓库不含 Client ID、令牌或代理凭据。
- [x] 在真实 KDE Wayland 会话中验证主题跟随、`.desktop` 文件校验（`desktop-file-validate` 通过，未安装到系统目录）、启动耗时与首次运行引导 QML 加载无报错（5 页完整人工点击流程未做）。
- [ ] 真实验证下载提速（含 ≥8 MB 文件分块、429 降级、代理）与登录持久化；未验证项如实记录。

## Comments

完整证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md)。分支 `ticket/06-final-validation`（基于 `integration/kde-onboarding` `d7e0b27`），含 1 个实测发现的单文件修复提交。

- **构建与测试**：复审修复后最终 `JOBS=4 scripts/check.sh` 干净通过，34 套 QtTest **668 passed / 0 failed / 2 skipped**（`importzip` 真实实验版包、`compat` 冻结缓存按设计跳过；较工单 06 原记录新增 6 项复审回归）。4 次全量运行中 2 次在 `HomeTests::windowPreferenceDefaultsToKeepAndIsRemembered` → `QTest::qWaitForWindowExposed`（`libQt6Widgets.so.6` 的 `__stack_chk_fail`）偶发 `stack smashing detected`；单跑 `tst_home` 3/3 通过（75 passed），随后 2 次全量均通过，已作为系统 Qt6/GCC 16 栈保护偶发问题如实记录。
- **真实 KDE Wayland**：临时 HOME 只读克隆 BreezeDark 配置，`--measure-startup` 稳定后 5 连测 123.83–128.36 ms（中位 125.22 ms），全新 HOME 冷启动 479.98 ms，均 `exit=0` 无阻塞；`platform=wayland`、`style=breeze`、`colorScheme=Breeze Dark`、`iconTheme=breeze-dark`、`font=Noto Sans 10pt`、`QPalette::Base=#141618`、`desktopFileName=org.laoqijun2.local-launcher`。真实进程在无/有 `setup.json` 下运行 8 s 均无 Qt/QML 报错；探针确认 Kirigami `homePage` 与 `onboardingPage`（4 步）实际加载；`desktop-file-validate` 通过。未做向导逐页人工点击、Wayland 截图、浅色主题或 X11 验证。
- **真实网络**：`mirror-probe.json` 缓存与首选来源在真实启动器及探针中验证（本次链路 `official` 665–736 ms 快于 `bmclapi` 1462 ms/超时，自动选中官方源）。用 `httpDownloadFetch()` + `downloadFiles()` 下载 Minecraft 1.20.1 官方客户端（23,028,853 B，SHA1 来自官方版本描述）时发现 `src/downloadfetch.cpp` 以 `offset > 0 && status == 206` 判定 `response.partial` 导致分块首块（offset=0）误降级；修复为 `!range.isEmpty() && status == 206` 后，3 个 206 Range 区间并发写入同一 `.part`、SHA1 校验通过、无残留 `.part`/`.part.meta`。本次链路 3 路分块 4020 ms 对比单连接 3058 ms，未测得提速，不声称提速；429 降级与代理仅由 `tst_chunked` / `tst_download` / `tst_downloadsupport` 注入接缝覆盖，未做真实 429/代理服务端实测。
- **密钥卫生**：主检出 `src/auth_local.h`（0600，`.gitignore` 排除）之外的 `git grep`、`git log --all -S` 与 `git diff` 均无 Client ID、令牌或代理密码；仅 `tests/tst_launch.cpp` 含虚构测试凭据。
- **未验证项**：真实微软账号登录与持久化/多账号/静默刷新/KWallet（需白名单获批应用、授权测试账号与交互式浏览器）；429 降级与代理的真机服务端；首次运行引导完整人工点击流程；真实下载提速结论。工单 01–05 的验收框中元数据并发预取接入生产调用点一项已按实际改为 `[ ]`，其余为 `[x]`。
- **复审修正（`review-fixes` 分支）**：`docs/evidence/integrated-validation.md` 已更新并发 Range 实测（3 路 `maxInFlight=3`，2010.67 ms，对照单连接 1527.14 ms，未测得提速）、流式错误正文 `.part` 修复、静默刷新失败保留微软账号、登录回传线程亲和与持久化、条件页与外观覆盖、Qt6Keychain/libcrypto 条件链接、QSS 修复与代理应用；工单 01 元数据并行预取验收框已按实际未接入生产并发调用点改为 `[ ]`。
- 集成分支收尾：`integration/kde-onboarding` @ `092be36`，最终验证 `scripts/check.sh` 34 套 / 668 passed / 0 failed / 2 项按设计跳过（`importzip` 真实包、`compat` 冻结缓存），`qmllint` 与 `desktop-file-validate` 均通过。证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md) 与 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)。
- 4 项验收条件中 3 项 `[x]` 已完成（全量构建与全部 QtTest、仓库/提交/差分无 Client ID 与凭据、真实 KDE Wayland 会话主题跟随与 `.desktop` 校验/启动耗时/QML 加载无报错）；剩余 `[ ]`「真实验证下载提速（含 ≥8 MB 文件分块、429 降级、代理）与登录持久化」有意保持未勾选：≥8 MB 并发 Range 分块与 SHA1 校验已在真实网络验证，但本次链路 3 路 2010.67 ms 慢于单连接 1527.14 ms、未测得提速；429 降级与代理仅由注入接缝单元测试覆盖，未搭建真实 429/代理服务端；真实微软账号登录持久化/多账号/静默刷新需白名单获批应用、授权测试账号与交互式浏览器，未实测，故如实保留未勾选。
