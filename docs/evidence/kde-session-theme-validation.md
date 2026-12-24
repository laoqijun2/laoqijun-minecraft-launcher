# 工单 02 实测：真实 KDE Wayland 会话中的主题同步与启动耗时

**结论：移除 `QT_QPA_PLATFORMTHEME=generic` 回退后，真实 KDE Plasma 6.8.4 Wayland 会话没有出现启动阻塞。** 首个可交互绘制在 124–199 ms 之间，且配色、图标、字体与 XDG 应用 ID 均跟随 BreezeDark / `org.laoqijun2.local-launcher`。因此不需要不阻塞替代方案，也未改动 `src/main.cpp` 或 `src/theme.cpp`。

## 环境与版本

- 发行版：CachyOS Linux，内核 `7.4.0-2-cachyos`，x86_64。
- 会话：`loginctl` 显示 `Type=wayland`、`Desktop=KDE`、`State=active`；`XDG_CURRENT_DESKTOP=KDE`、`XDG_SESSION_TYPE=wayland`、`WAYLAND_DISPLAY=wayland-1`、`KDE_SESSION_VERSION=6`、`KDE_FULL_SESSION=true`。未设置 `QT_QPA_PLATFORM`、`QT_QPA_PLATFORMTHEME` 或 `QT_QPA_PLATFORM=offscreen`。
- 软件包：Qt `6.12.1`（`qmake6 -query QT_VERSION`）、GCC `16.2.1 20261122`、`plasma-workspace`/`plasma-desktop`/`plasma-integration`/`breeze` `6.8.4-1.1`、`kwin` `6.8.4-3.1`、`kconfig`/`kconfigwidgets`/`kwindowsystem`/`breeze-icons` `6.33.0-1.1`、`desktop-file-validate 0.29`。
- Qt 平台主题插件：`/usr/lib/qt6/plugins/platformthemes/KDEPlasmaPlatformTheme6.so`（由 Qt 在 KDE 会话中自动选择，`QT_QPA_PLATFORMTHEME` 为空）。
- 当前桌面配色：`~/.config/kdedefaults/kdeglobals` 中 `[General] ColorScheme=BreezeDark`、`[Icons] Theme=breeze-dark`、`[KDE] widgetStyle=Breeze`；`~/.config/kdeglobals` 中 `[General] ColorSchemeHash=27363f5706202c1c8261fbda7381ddaab8ad48f3`，`[Colors:Window] BackgroundNormal=32,35,38`、`[Colors:View] BackgroundNormal=20,22,24`、`[Colors:Selection] BackgroundNormal=61,174,233`、`[Colors:Button] BackgroundNormal=41,44,48`、`ForegroundNormal=252,252,252`。
- 工作树与基线：`.worktrees/ticket-02`（分支 `ticket/02-kde-verify`，基于 `integration/kde-onboarding` 的 `1d92095`）。`src/main.cpp` 已无 `QT_QPA_PLATFORMTHEME=generic` 回退，仅在 `main()` 中调用 `kde_theme::applyDesktopIntegration(&app)`。`docs/evidence` 中此前没有真实 KDE 会话的启动耗时基线；工单 02 原有记录为 offscreen 首帧 90.48 ms。

## 构建

```sh
cd .worktrees/ticket-02
mkdir -p build/app
qmake6 -o build/app/Makefile launcher.pro CONFIG+=release
make -C build/app -j4
```

发布构建成功（退出码 0）。

运行期观测另用一个临时探针 `build/theme-probe/probe.cpp`（未提交，位于忽略目录 `build/`），直接链接 `src/theme.cpp`，调用 `kde_theme::applyDesktopIntegration(&app)` 后打印 `QGuiApplication::platformName()`、`desktopFileName()`、`QIcon::themeName()`、`colorSchemeName()`、`isDarkScheme()`、字体与 `QPalette` 各角色颜色：

```sh
g++ -O2 -std=c++17 -mno-direct-extern-access $(pkg-config --cflags Qt6Widgets Qt6Gui Qt6Core) \
    -I../../src probe.cpp ../../src/theme.cpp -o probe \
    $(pkg-config --libs Qt6Widgets Qt6Gui Qt6Core)
```

## 隔离方式

所有应用运行均使用临时 `HOME`，并只**只读复制**当前用户的 KDE 配置到临时目录，以复现真实 BreezeDark 会话的配色/图标/字体而不写入用户数据：

```sh
T_HOME=$(mktemp -d)
mkdir -p "$T_HOME/.config/kdedefaults" "$T_HOME/.local/share" "$T_HOME/.cache"
cp ~/.config/kdeglobals "$T_HOME/.config/kdeglobals"
cp ~/.config/kdedefaults/kdeglobals "$T_HOME/.config/kdedefaults/kdeglobals"
export HOME="$T_HOME" \
       XDG_CONFIG_HOME="$T_HOME/.config" \
       XDG_CONFIG_DIRS="$T_HOME/.config/kdedefaults:/etc/xdg:/usr/share/cachyos-kde-settings/xdg" \
       XDG_DATA_HOME="$T_HOME/.local/share" \
       XDG_CACHE_HOME="$T_HOME/.cache"
```

## 启动耗时（`--measure-startup`）

`StartupMeasure` 打印的 `platformName()` 为 `wayland`，确认是在真实 Wayland 合成器上的窗口绘制，而不是 offscreen。

| 场景 | 命令 | 首帧（ms） |
| --- | --- | --- |
| 全新空临时 HOME，第 1 次（冷） | `timeout 30 env HOME=$T_HOME ... ./build/app/local-launcher --measure-startup` | 199.35 |
| 同一临时 HOME，第 2 次 | 同上 | 135.47 |
| 克隆真实 KDE 配置，第 1 次 | 同上（克隆 `kdeglobals` 后） | 188.81 |
| 克隆真实 KDE 配置，第 2–6 次 | 同上 | 131.09 / 120.95 / 120.80 / 136.31 / 128.01 |
| 最终 7 连测（`loadavg` 前 `6.87 4.93 3.73`，后 `6.87 4.93 3.73`） | 同上 | 128.44 / 125.45 / 127.85 / 124.71 / 127.39 / 123.52 / 128.01 |

7 连测中位数 **127.39 ms**、范围 **123.52–128.44 ms**；所有 15 次运行均 `exit=0`、无超时、无阻塞。对照：在当前 KDE 会话中显式设置 `QT_QPA_PLATFORMTHEME=generic`（模拟移除前的回退行为）首帧为 103.34 / 95.40 / 94.62 ms，但主题同步失效（见下）；20–30 ms 级差异不构成阻塞，且明显小于页面缓存/系统负载波动。

## 主题与桌面集成观测

同一临时 HOME 下运行 `./build/theme-probe/probe`：

| 观测项 | KDE 默认（无 `QT_QPA_PLATFORMTHEME`） | 显式 `QT_QPA_PLATFORMTHEME=generic` | 显式 `QT_QPA_PLATFORMTHEME=breeze` |
| --- | --- | --- | --- |
| `platformName` | `wayland` | `wayland` | `wayland` |
| `QApplication::style()` | `breeze` | `fusion` | `breeze` |
| `desktopFileName()` | `org.laoqijun2.local-launcher` | `org.laoqijun2.local-launcher` | `org.laoqijun2.local-launcher` |
| `colorSchemeName()` | `Breeze Dark` | `Breeze` | `Breeze Dark` |
| `isDarkScheme()` / `styleHints()->colorScheme()` | `1` / `2`（Dark） | `0` / `0`（Unknown） | `1` / `2`（Dark） |
| `QIcon::themeName()` / `effectiveIconTheme()` | `breeze-dark` / `breeze-dark` | `breeze` / `breeze` | `breeze-dark` / `breeze-dark` |
| `QGuiApplication::font()` | `Noto Sans 10 pt` | `Sans Serif 9 pt` | `Noto Sans 10 pt` |
| `QPalette::Window` / `WindowText` | `#202326` / `#fcfcfc` | `#efefef` / `#000000` | `#202326` / `#fcfcfc` |
| `QPalette::Base` / `Text` | `#141618` / `#fcfcfc` | `#ffffff` / `#000000` | `#141618` / `#fcfcfc` |
| `QPalette::Button` / `ButtonText` | `#292c30` / `#fcfcfc` | `#efefef` / `#000000` | `#292c30` / `#fcfcfc` |
| `QPalette::Highlight` / `HighlightedText` | `#3daee9` / `#fcfcfc` | `#308cc6` / `#ffffff` | `#3daee9` / `#fcfcfc` |

KDE 默认下 `QPalette` 与 `~/.config/kdeglobals` 的 BreezeDark 颜色一致（`#202326` = `32,35,38`，`#141618` = `20,22,24`，`#292c30` = `41,44,48`，`#3daee9` = `61,174,233`，`#fcfcfc` = `252,252,252`）；`Breeze` 样式、`breeze-dark` 图标主题与 `Noto Sans` 字体均来自 KDE 平台主题。`generic` 回退则会退化为 Fusion 浅色配色与 `breeze` 图标，无法跟随当前 BreezeDark 桌面。显式 `QT_QPA_PLATFORMTHEME=breeze` 同样得到 BreezeDark 结果，说明玩家显式设置仍被尊重。

## `.desktop` 文件与首次运行引导

```sh
desktop-file-validate org.laoqijun2.local-launcher.desktop
# 退出码 0，无输出
```

`org.laoqijun2.local-launcher.desktop` 的 `StartupWMClass=org.laoqijun2.local-launcher`、文件名（App ID）与 `QGuiApplication::desktopFileName()` 的 `org.laoqijun2.local-launcher` 一致。该文件尚未安装到 `/usr/share/applications/`（本次未修改系统目录）。

首次运行引导 QML 在真实 KDE 会话中加载检查（全新临时 HOME，`setup.json` 不存在，因此启动 `qrc:/Main.qml` 的 Kirigami 向导并等待用户操作）：

```sh
timeout 8 env HOME="$T_HOME" ... ./build/app/local-launcher >"$OUT" 2>&1
# exit=124（8 秒超时，向导仍等待用户输入，符合预期）
```

输出为空，无任何 Qt/QML 报错、警告或 `Cannot`/`Failed` 行；未向用户桌面写入配置。

## 限制与说明

- 为避免修改用户数据，应用和探针都在临时 `HOME` 下运行。若直接以用户真实 `HOME` 运行探针，KF6 的 `KConfig` 会尝试创建 `~/.config/proberc`；本会话文件沙箱不允许写用户 `~/.config`，于是弹出 `kdialog` 模态提示并阻塞——这是沙箱写入限制，不是启动器或 KDE 平台主题的问题。克隆真实 `kdeglobals` 到临时 `HOME` 后未再出现该提示。
- 启动耗时是单次首帧时间，`--measure-startup` 在首个 `QEvent::Paint` 后的下一轮事件循环退出，不含游戏启动耗时及后续首页检查；测量期间 `loadavg` 约 6.9（6 逻辑 CPU），未做统计置信区间，仅用于判断有无阻塞。
- 未采集 Wayland 桌面截图（环境无 `grim`/`spectacle` 可用）；视觉结论以运行期 `QPalette`、样式、图标主题与字体观测为准。
- 未覆盖非 BreezeDark 的浅色 KDE 配色、其他 `QT_QPA_PLATFORMTHEME` 值、X11 会话或 Windows/macOS 平台。
