# 07 实现证据：删除 Widgets 界面层（产品代码 / 构建 / 主入口 / QML 占位）

> 范围：工单 07 的「删除 Widgets 界面层」部分（`widgets-removal` 代理）。测试文件迁移（`tst_qmlshell`、`tst_quit`、`tst_mirror_auth`、`tst_isolation`、`tst_import*`、`tst_accountscontroller`、`tst_qmlpages` 等）由并行代理 `widgets-test-migration` 负责；本证据只记录产品代码、构建配置、主入口、QML 占位与旧 UI 测试文件删除。

## 1. 结论

- 经典 Widgets 界面层已整体删除：`Home`、`CatalogDialog`、`ModDependencyDialog`、`HomeController`、`ImportDialog` 与启动器对 `QtWidgets` 的链接全部移除。
- 启动器现在是 QML-only：`QGuiApplication` + QML 外壳；`ldd` 不再出现 `libQt6Widgets`；`src/` 中无 `QWidget/QDialog/QMessageBox/QPushButton/QTreeWidget/QApplication/...` 使用（仅保留说明性中文注释）。
- 迁移与适配：`MicrosoftAuthSetup` 从 `home.h` 迁入 `auth.h`；`ImportDialog` 从 `import.h/.cpp` 拆出删除；`AppController` 只保留唯一 QML 主窗口的窗口动作与原有退出/取消语义；`main.cpp` 删除经典 Home 全部接线并保留批次 1–3 集成与验证入口。
- 构建：应用与 CLI 均成功；二进制 4,720,496 字节（4.5 MiB），`ldd` 中 Qt6 库 13 项且无 Widgets；offscreen 六页冒烟、`--measure-startup`、`--screenshot` 均通过。

## 2. 删除清单与行数

### 2.1 删除的源文件（`ops_remove`；行数为 HEAD 版本 `git show HEAD:<file> | wc -l`）

| 文件 | 行数 | 说明 |
|---|---:|---|
| `src/home.cpp` | 2285 | 经典 Home 窗口（Widgets） |
| `src/home.h` | 297 | 经典 Home 类；`MicrosoftAuthSetup` 已迁至 `auth.h` |
| `src/catalogdialog.cpp` | 1574 | 版本清单/安装对话框 |
| `src/catalogdialog.h` | 130 | 同上 |
| `src/moddialog.cpp` | 339 | 模组前置库对话框 |
| `src/moddialog.h` | 68 | 同上 |
| `src/homecontroller.cpp` | 125 | 经典 Home 过渡桥控制器 |
| `src/homecontroller.h` | 77 | 同上 |
| **源文件合计** | **4895** | |
| `tests/ui.pro` | 29 | 旧 UI 测试工程（删除；迁移由 07b 覆盖） |
| `tests/tst_home.cpp` | 6126 | 旧 UI 测试（删除；迁移由 07b 覆盖） |
| `tests/homecontroller.pro` | 14 | 旧 HomeController 测试工程 |
| `tests/tst_homecontroller.cpp` | 132 | 旧 HomeController 测试 |
| **测试文件合计** | **6301** | |

### 2.2 拆分/清理的文件（`git diff --numstat`，仅本任务文件）

| 文件 | 删 | 增 | 说明 |
|---|---:|---:|---|
| `src/import.cpp` | 494 | 0 | 删除 `ImportDialog` 实现（原 1583–2061 行）与 QWidget/QDialog/theme 专用 include |
| `src/import.h` | 62 | 0 | 删除 `ImportDialog` 声明、`QDialog` include 与控件前向声明；保留 `ImportApp/ImportPlan/ImportPreview/ImportSetup` 等 |
| `src/appcontroller.cpp` | 67 | 8 | 删除经典窗口切换；`hideAll/restoreActive/handleWindowIntent` 只作用于 QML 主窗口 |
| `src/appcontroller.h` | 18 | 8 | 删除 `setClassicWindow/classicWindowVisible/hideClassic/showClassic/windowVisibilityChanged`、`QWidget` 前向声明与 `HiddenTarget::Classic` |
| `src/theme.cpp` | 82 | 0 | 删除 `semanticColor/semanticColorHex/semanticTextStyle/paletteTextStyle/paletteStyleSheet` 等 Widgets 专用 helper；保留 KDE 集成 |
| `src/theme.h` | 14 | 0 | 删除对应声明、`QPalette`/`QColor` 依赖与 `SemanticColor` |
| `src/main.cpp` | 296 | 202 | 重写入口：`QGuiApplication`、删除 Home/HomeController/经典桥与 `--measure-restore/StartupMeasure`；保留全部集成与验证入口 |
| `src/auth.h` | 0 | 12 | 新增 `struct MicrosoftAuthSetup`（放在 `MicrosoftAuth` 之后，注释保留并注明迁移） |
| `src/importcontroller.h` | 3 | 3 | 仅更新 2 行注释（去掉对已删除 `ImportDialog` 的引用） |
| `qml/Main.qml` | 14 | 19 | 删除 `openClassicButton`/`app.showClassic()`；占位改为「页面加载失败或尚未就绪」+「重试」+「返回首页」+ 首页「重新运行首次运行引导」 |
| `launcher.pro` | 2 | 10 | 去掉 `widgets` 与 8 个被删文件条目；加注释说明不再链接 QtWidgets |
| `scripts/check.sh` | 2 | 0 | 删除 `ui` 与 `homecontroller` 两行套件；其他套件行未动 |

**范围外但必须的最小改动**（已在报告中列出原因）：

- `src/accountscontroller.h`（-1 行）：删除 `#include "home.h"`。`auth.h` 已在上一行被包含，`MicrosoftAuthSetup` 迁移后仅此一行阻塞编译；该文件在「不要改」清单内，但没有它应用无法编译。
- `qml/QuitConfirmDialog.qml`（-2/+1 行）：仅替换两行过期注释（「不依赖旧 HomePage 结构 / 后续批 1 外壳重写」），无行为变化；原因是清理 `qml/` 中旧 HomePage 引用。

## 3. 迁移说明

### 3.1 `MicrosoftAuthSetup` → `auth.h`

- `struct MicrosoftAuthSetup` 原样（字段与注释）移到 `src/auth.h` 末尾，位于 `MicrosoftAppConfig`/`AuthHttp`/`AuthBrowser`/`AuthCallbackFactory`/`MicrosoftAuth` 之后。
- `src/accountscontroller.h` 原本同时 include `auth.h` 与 `home.h`，现仅删除 `home.h` 一行。`src/main.cpp` 不再 include `home.h`。
- 旧测试中的 `#include "home.h"`（`tst_mirror_auth.cpp` 等）由 07b 改为 `auth.h`/控制器头；`tst_accountscontroller`、`tst_qmlpages` 现均在 `build-clean` 下通过。

### 3.2 `ImportDialog` 拆分

- `import.h` 删除 `class ImportDialog`（原 158 行起）及 `QDialog` include、`QComboBox/QLabel/QLineEdit/QPushButton/QTreeWidget` 前向声明；`ImportSetup`、`ImportPreview`、`ImportApp` 等导入逻辑完整保留。
- `import.cpp` 删除 `ImportDialog` 全部实现（原 1583–2061 行，共 494 行），并删除仅它使用的 `theme.h`、`QColor/QComboBox/QFileDialog/QHBoxLayout/QHeaderView/QLabel/QLineEdit/QPushButton/QSignalBlocker/QSizePolicy/QTreeWidget/QTreeWidgetItem/QVBoxLayout` include；导入逻辑所需的 `QRegularExpression/QJsonArray/QSet/QDateTime/QSaveFile/QTemporaryDir/QCoreApplication/QEventLoop/QThread` 保留。
- `ImportController` 继续通过 `import.h` 使用 `ImportApp`；`importcontroller.h/.cpp` 无行为改动（仅 `importcontroller.h` 两行注释去掉旧 `ImportDialog` 字样）。

### 3.3 `AppController` 清理后的 API（供 07b/主代理核对）

**移除**：`setClassicWindow(QWidget*)`、`classicWindowVisible()`（含 Q_PROPERTY）、`hideClassic()`、`showClassic()`、signal `windowVisibilityChanged()`、私有 `showClassicWindow()`、`m_classicWindow`、`QWidget` 前向声明；`HiddenTarget` 枚举简化为 `bool m_hiddenByPolicy`。

**保留（语义不变）**：

- 关闭协调：`quitDialogVisible/quitDescription/busySummary/canQuit/quitting/confirmOnClose`、`requestClose()/confirmClose()/cancelClose()`、`registerCancelable()/removeCancelable()`、`setQuitDialogAvailable()`、`quit.json` 持久化（`confirmOnClose`）、`closeConfirmed`/`quitRequested` 信号、1.5 s 有界等待 + 事件分片、`setForceExitHandler` 兜底、`setGlobalCancelHandler`、`setDetachHandler`/`setGameRunningProvider`/`detachGame()`/`gameRunning()`。
- 窗口动作：`setMainWindow(QWindow*)`、`hideAll()`、`restoreActive()`、`handleWindowIntent(Keep/Hide/Restore/Quit)`。`hideAll` 仅在主窗口可见时隐藏并置 `m_hiddenByPolicy`；`restoreActive` 退出中忽略、仅在策略隐藏过时恢复；`showMainWindow` 置位清空后 `show/raise/requestActivate`。
- 导航/来源文案：`navigate()` + `navigationRequested`、`sourceStatusText`/`setSourceStatusText`/`sourceStatusChanged`。

### 3.4 `main.cpp` 重写

- `QApplication` → `QGuiApplication`（`<QGuiApplication>`、`<QIcon>`；无任何 Widgets include）；`QEvent`/`QApplication` include 删除。
- 删除：`Home window`、`HomeController homeController`、所有 `window.setCloseHandler/setCancelableRegistry/setCatalogSetup/setInstallSetup/setImportSetup/setModDependencySetup/setAccountSelectionHandler/setMicrosoftAuthSetup/setWindowIntentHandler/setReportHandler/setOnboardingLauncher/reloadExternalSettings/detachGame/gameRunning/cancelBackgroundWorkAndWait`、`window.show()`、`appController.setClassicWindow`、`homeController` 两个连接与 `showOnboarding` lambda、`measureRestore` 分支、`StartupMeasure` 类与 `--measure-restore`。
- 保留并核对：`AppController` 全量接线、`OnboardingController`、`DownloadController`、`SettingsController`、`AccountsController`、`InstancesController`、`ImportController`、`ModsController`、9 个上下文属性（app/downloads/launcher/instances/importer/accounts/settings/mods/kdeColorScheme/needsOnboarding）、引导登录 worker（受管 `onboardingPool` + 取消注册 + 设备码 + 凭据保存）、`LAUNCHER_VERIFY_SIGNIN`/`LAUNCHER_VERIFY_AUTH_NO_BROWSER`、异步源探测（首帧后、`official-only` 时不探测）、`render.json` 低占用、`--measure-startup`、`--quit-after`、`--start-page`、`--screenshot`、`--verify-download/--verify-download-version/--verify-install`、`aboutToQuit` 清理。
- `detach`/`gameRunning` 仅接 `InstancesController`；`appController.setMainWindow(qmlWindow)` 保留。
- QML 外壳加载失败：stderr 输出 `无法加载 QML 外壳 qrc:/Main.qml，启动器退出` 并返回 2（不再回落到任何 Widgets 界面）；页面级失败由 `Main.qml` 占位错误页处理。
- `aboutToQuit`：原 `window.cancelBackgroundWorkAndWait(150)` 替换为 `instancesController.cancelBackgroundWorkAndWait(150)` + `accountsController.cancelBackgroundWorkAndWait(150)`（取消启动准备/检查/刷新并排空各自受管线程池），连同 `onboardingPool`、`probePool`、全局池与 `qmlEngine.reset()` 保留；任一未排空仍 `_Exit(0)` 兜底。
- **`--measure-startup` 退出修复**：原 `QTimer::singleShot(0, &app, [] { QCoreApplication::quit(); });` 在本分支的 `QGuiApplication` 进程里首帧后不退出（实测 `quit()` 在首帧时点为空操作，`--measure-startup` 进程挂住；用 `git archive HEAD` 构建的旧 `QApplication` 版本可正常退出）。改为在 `frameSwapped` 回调里排队回主线程调用 `QCoreApplication::exit(0)`：
  `QMetaObject::invokeMethod(&app, [] { QCoreApplication::exit(0); }, Qt::QueuedConnection);`
  已在 offscreen 软件渲染、Wayland 软件渲染与 Wayland 硬件渲染三种后端验证正常打印 `first frame` 并退出（exit 0）。
- 引导重开：原 `homeController->onboardingRequested → showOnboarding` 删除；`Main.qml` 已监听 `settings.onboardingRequested`（`SettingsController` 在设置页保存时发出）并调用 `startOnboarding()`；`tst_qmlshell` 的该用例通过。

### 3.5 QML 占位（`qml/Main.qml`）

- 删除 `openClassicButton` 与 `app.showClassic()` 调用（整个 `qml/` 已无 `showClassic/hideClassic/classic/经典界面/HomeController/旧 HomePage` 引用）。
- 新增 `property bool pageLoadPending` 与 `retryPage()`：点击「重试」时置位，`pageLoader.source` 绑定为 `root.onboardingNeeded || root.pageLoadPending ? "" : root.currentPageSource`，经 `Qt.callLater` 复位，使 Loader 卸载后重新加载当前页面。
- 占位文案：标题 `页面加载失败或尚未就绪`；首页正文说明可重试或重新运行引导，其他页说明可重试或返回首页；按钮 `retryButton`（重试）、`reopenOnboardingButton`（仅首页）、`placeholderBackButton`（非首页）；保留 `pagePlaceholder`、`pageKey`、`placeholderTitle/placeholderText` 对象名。
- `tst_qmlshell` 已由 07b 适配并验证：`retryButton`、`pageLoadPending` 切换、`openClassicButton == nullptr`、`placeholderTitle` 新文案等。

## 4. 验证

### 4.1 构建（独立目录，`-j2`）

```sh
mkdir -p build-clean/app && qmake6 -o build-clean/app/Makefile launcher.pro CONFIG+=release && make -s -C build-clean/app -j2
# build exit=0
mkdir -p build-clean/cli && qmake6 -o build-clean/cli/Makefile tools/cli.pro && make -s -C build-clean/cli -j2
# build exit=0
```

- 应用：`build-clean/app/laoqijun-minecraft-launcher`，**4,720,496 字节**（改动前 HEAD 版本 5,294,376 字节，本次取证用 `git archive HEAD` 构建对照）。
- CLI：`build-clean/cli/launcher-cli`，3,096,120 字节。
- `launcher.pro`：`QT += concurrent svg network qml quick`（无 `widgets`）；被删 8 个源文件条目全部移除；新增控制器与 QML 资源保留。
- `ldd build-clean/app/laoqijun-minecraft-launcher | grep -i Qt6`：`libqt6keychain.so.1, Qt6Svg, Qt6Quick, Qt6OpenGL, Qt6Gui, Qt6Concurrent, Qt6Qml, Qt6Network, Qt6Core, Qt6DBus, Qt6QmlMeta, Qt6QmlModels, Qt6QmlWorkerScript`；`grep -ci widgets` = **0**。
- `tools/cli.pro` 未改（仍只编核心）。

### 4.2 代码静态检查

- `grep -rnE 'QtWidgets|QWidget|QDialog|QMessageBox|QFileDialog|QInputDialog|QPushButton|QComboBox|QTreeWidget|QApplication|QStyleSheet' src/ tools/ launcher.pro`：除 `launcher.pro` 第 1 行说明性注释（「不再链接 QtWidgets」）外无命中。
- `grep -rn 'showClassic|hideClassic|classic|Classic|经典|HomeController|旧 HomePage' qml/`：0 命中。
- `src/` 中残留的「经典」字样仅为未改动文件里的历史注释或「经典 zlib」技术术语（`downloadcontroller.cpp`、`importcontroller.cpp`、`instancescontroller.cpp/.h`、`credentials.h`、`modscontroller.h`、`forgeinstall.cpp`、`compat.cpp`），不构成入口或用户文案；因文件不在本任务范围未改。
- `qmllint qml/Main.qml`、`qml/QuitConfirmDialog.qml`、`qml/pages/HomePage.qml`、`qml/pages/InstancesPage.qml`：exit 0（无输出）。`AccountsPage.qml`、`DownloadPage.qml`、`ModsPage.qml`、`SettingsPage.qml`、`dialogs/InstallConfirmDialog.qml`、`dialogs/InstallProgressDialog.qml` 直接运行 `qmllint` 返回 255 且无任何诊断输出；这些文件本任务未修改（`git status` 无改动），同版本 `HEAD` 即如此；六页均已通过 Loader 冒烟与 `tst_qmlshell`/`tst_qmlpages` 验证，故按既有 qmllint 工具问题记录。

### 4.3 套件结果（`build-clean/<suite>`，`QT_QPA_PLATFORM=offscreen`）

以下为本任务取证时（07b 迁移完成后）的运行结果，全部为 `-silent` 运行：

| 套件 | 结果 |
|---|---|
| download | 48 passed, 0 failed |
| downloadengine | 18 passed, 0 failed |
| downloadcontroller | 20 passed, 0 failed |
| install | 46 passed, 0 failed |
| catalog | 16 passed, 0 failed |
| versionmodel | 13 passed, 0 failed |
| settingscontroller | 16 passed, 0 failed |
| modscontroller | 13 passed, 0 failed |
| instancescontroller | 13 passed, 0 failed |
| importcontroller | 12 passed, 0 failed（首轮曾因 07b fixture 的 JSON 字符串拼接错误失败，07b 修正后通过） |
| qmlshell | 10 passed, 0 failed |
| quit | 16 passed, 0 failed |
| qmlpages | 7 passed, 0 failed |
| accountscontroller | 21 passed, 0 failed |
| mirror_auth | 5 passed, 0 failed（07b 重写期间曾失败，修正后通过） |
| isolation | 5 passed, 0 failed（07b 重写期间曾失败，修正后通过） |
| import | 8 passed, 0 failed |
| importzip | 15 passed, 1 skipped |
| accounts | 8 passed, 0 failed |
| window | 13 passed, 0 failed |
| instances | 14 passed, 0 failed |
| moddeps | 25 passed, 0 failed |

未运行：`scripts/check.sh` 全量（按分工不运行）；Windows/macOS（非本机）。`tests/` 下其他测试的迁移与 .pro 修改均由 07b 负责，不在本表之外重复验证。

### 4.4 offscreen 冒烟（隔离临时 HOME，预置 `setup.json` completed=true 与 `source.json` official-only，避免后台测速）

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  build-clean/app/laoqijun-minecraft-launcher --start-page <page> --quit-after 1800
```

| 页面 | exit | QML/error/warning 行数 | 末行 |
|---|---:|---:|---|
| home | 0 | 0 | `quit-after: confirmClose returned at 2105.47 ms (quitting=1)` |
| download | 0 | 0 | `... at 2159.41 ms (quitting=1)` |
| instances | 0 | 0 | `... at 2095.16 ms (quitting=1)` |
| mods | 0 | 0 | `... at 2086.24 ms (quitting=1)` |
| accounts | 0 | 0 | `... at 2151.72 ms (quitting=1)` |
| settings | 0 | 0 | `... at 2101.92 ms (quitting=1)` |

六页均无 QML 报错/警告，退出码 0，无残留进程（`ps -eo pid,comm | grep -i laoqijun` 为空）。

### 4.5 `--measure-startup`（QML 首帧口径）

| 后端 | 输出 | exit |
|---|---|---|
| offscreen + `QT_QUICK_BACKEND=software` | `first frame: 247.14 ms` / `quit: aboutToQuit at 247.24 ms` | 0 |
| Wayland + 软件渲染 | `first frame: 348.61 ms` / `quit: aboutToQuit at 348.70 ms` | 0 |
| Wayland + 硬件渲染 | `first frame: 554.92 ms` / `quit: aboutToQuit at 573.88 ms` | 0 |

（受同机其他代理并行构建/测试负载影响，绝对数值高于历史热态基线 351.3 ms 或与之同量级；本表只用于证明入口可用与正常退出，不作为性能对比。）

### 4.6 截图（`--screenshot`，offscreen 软件渲染，1040×720）

- `docs/evidence/screenshots/home-final.png`（113,749 字节；sha256 `bc773d38…`，与既有 `home.png` 完全一致，说明首页渲染未变）。
- `docs/evidence/screenshots/download-final.png`（154,137 字节；sha256 `caacc3b3…`；与既有 `download-page.png` 不同，为当前清单/状态渲染结果）。
- 两张图均为 `screenshot: saved 1040x720`，随后走确认退出（exit 0）。

## 5. 未完成 / 风险

1. **真实 KDE 完整流程冒烟**（首次引导 → 下载安装 → 启动 → 实例 → 导入 → 账号 → 模组 → 设置 → 诊断 → 退出）未在本任务执行，属工单 09/主代理；本任务只做了 offscreen 六页、Wayland 首帧与截图。
2. `--measure-restore` 与 `StartupMeasure` 已按工单删除；`docs/evidence/qml-rewrite-shell-download-validation.md` 与工单 09 文档中仍有对它的描述，需 09/主代理更新（`.scratch` 与 `docs/evidence` 其他文件不在本任务范围）。
3. 真实 KDE 会话下的窗口动作（Hide/Restore/完全退出）仅由 `tst_quit`/`tst_qmlshell` 的 offscreen 用例覆盖；Wayland 真实会话的 `--start-page` 通过截图与 `--measure-startup` 验证，未做完整点击流。
4. 旧 `tst_home` 的测试主题迁移覆盖由 07b 在 `docs/evidence/qml-rewrite-validation.md` / 测试迁移记录中说明；本证据不含迁移映射。
5. `--verify-download` / `--verify-install` 需要真实网络，未在本次运行（接线保留且代码路径未改，仅删除 `window.*` 与 `--measure-restore` 引用）。
6. `qmllint` 对 6 个改动外页面返回 255 且无输出（详见 4.2）；`Main.qml` 与 `HomePage.qml` exit 0。若 09 要求所有页面 `qmllint` 0 错误，需另查该 qmllint 版本行为。
7. `src/accountscontroller.h` 与 `qml/QuitConfirmDialog.qml` 的两处范围外最小改动已在第 2 节说明；其余「不要改」文件均未触碰（`git status` 中 tests/ 下的其他改动来自 07b）。

## 6. 复现命令

```sh
# 构建（本任务使用的独立目录）
mkdir -p build-clean/app build-clean/cli
qmake6 -o build-clean/app/Makefile launcher.pro CONFIG+=release && make -s -C build-clean/app -j2
qmake6 -o build-clean/cli/Makefile tools/cli.pro && make -s -C build-clean/cli -j2

# Widgets 残留检查
grep -rnE 'QtWidgets|QWidget|QDialog|QMessageBox|QPushButton|QTreeWidget|QApplication' src/ tools/ launcher.pro
ldd build-clean/app/laoqijun-minecraft-launcher | grep -i widgets || echo 'no Qt6Widgets'
grep -n 'widgets' launcher.pro
grep -rn 'showClassic\|hideClassic\|classic\|经典界面\|HomeController\|旧 HomePage' qml/ || echo 'qml clean'
```
