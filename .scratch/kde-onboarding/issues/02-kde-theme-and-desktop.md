# 02: KDE 主题同步与桌面集成

**What to build:** 启动器跟随当前 KDE 桌面外观，并以标准 XDG 应用 ID 接入桌面会话。

**Status:** ready-for-agent

## 验收条件

- [x] 移除 `src/main.cpp` 的 `QT_QPA_PLATFORMTHEME=generic` 回退；在真实 KDE 会话中复测启动耗时，若仍阻塞则记录证据并采用不阻塞的替代方案。
- [x] 移除硬编码深色 QSS，改为读取系统 `QPalette`/KColorScheme、Breeze 图标主题与系统字体；Kirigami 外壳跟随 KDE 主题。
- [x] 使用 XDG 应用 ID `org.laoqijun2.local-launcher`：`QGuiApplication::setDesktopFileName()`、安装 `.desktop` 文件、窗口 WMClass 与图标（`assets/org.laoqijun2.local-launcher.svg` 已加入 `assets/art.qrc` 与 `launcher.pro` 的 `INSTALLS`，窗口图标同步使用该资源）。
- [x] 尊重玩家显式设置的 `QT_QPA_PLATFORMTHEME` 与主题偏好，不强制覆盖。

## Comments

- 已在 offscreen 下测得首帧 90.48 ms（无 generic 回退）。
- 真实 KDE Plasma 6.8.4 Wayland 会话复测见 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)：`wayland` 平台首帧 123.52–128.44 ms（7 连测中位 127.39 ms，冷启动 199.35 ms），无阻塞；`style=breeze`、`QIcon::themeName=breeze-dark`、`colorSchemeName=Breeze Dark`、`QPalette::Base=#141618`、`desktopFileName=org.laoqijun2.local-launcher`；`desktop-file-validate` 通过，首次运行引导 QML 无报错。无需不阻塞替代方案，未改动源码。
- 复审补充：`src/main.cpp` 现按 `setup.json` 的 `appearance`（dark/light）应用显式覆盖（`kde_theme::applyAppearanceOverride`），`system` 保持 KDE 默认；`tst_qmlshell` 覆盖该行为。
- 集成分支收尾：`integration/kde-onboarding` @ `092be36`，最终验证 `scripts/check.sh` 34 套 / 668 passed / 0 failed / 2 项按设计跳过（`importzip` 真实包、`compat` 冻结缓存），`qmllint` 与 `desktop-file-validate` 均通过。证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md) 与 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)。
- 4 项验收条件全部 `[x]` 完成：移除 `QT_QPA_PLATFORMTHEME=generic` 并在真实 KDE Wayland 会话中复测无阻塞；移除硬编码 QSS 并跟随系统调色板/Breeze 图标/字体；XDG 应用 ID `org.laoqijun2.local-launcher` 与 `.desktop`/WMClass/图标资源一致；尊重玩家显式平台主题与外观覆盖（`system`/`dark`/`light`）。
