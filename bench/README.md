# 工单 30：Qt 界面方案实测工具

这里保存比较 Qt Widgets 与 Qt Quick 两种界面的可复现基准代码、夹具与原始结果生成脚本。
它不属于产品构建（`launcher.pro` / `scripts/check.sh` 不编译这些文件），只用于工单 30 的实测与复核。
结论与数据见 [`docs/evidence/ticket-30-qt-ui.md`](../../docs/evidence/ticket-30-qt-ui.md)。

## 候选方案

| 候选 | 二进制 | 说明 |
| --- | --- | --- |
| Qt Widgets | `build/app/local-launcher`（生产）与 `build/bench-widgets/bench-widgets`（基准驱动） | 维护中的完整界面。基准驱动直接实例化 `Home` 与 `CatalogDialog`，只注入本地夹具、读取真实控件位置/状态；不重写界面。 |
| Qt Quick | `build/bench-quick/bench-quick` | 最小等价候选：`bench/quick/Home.qml` + `quickbridge.*`，与 Widgets 使用 `src/` 的同一套应用接口（`AccountStore`、`InstanceStore`、`WindowSettings`/`WindowPolicy`、`checkLocalGame`、`GameLauncher`、`loadCatalog`、`previewVersion`、`installVersion`、`extractZip`）。不复制安装、账号、实例或启动规则。 |

Qt Quick 候选覆盖工单 30 比较的操作：恢复上次实例/账号、检查、启动、三种窗口行为、600 个版本的长列表滚动与预览、实例切换、确认安装与进度。
它**不**实现完整产品里的微软登录、导入、Forge/Fabric/Quilt/Loader/OptiFine 窗口等功能，所以不是可发布的替代品；
是否把维护中的界面改写为 Qt Quick，由实测数据决定（结论是保留 Qt Widgets，避免重写）。

Quick 两种发布配置都测：

- 默认 RHI/OpenGL（Xvfb 上由 Mesa llvmpipe 提供 GLX）；
- `QT_QUICK_BACKEND=software` 软件渲染后端（低配置设备可选项）。
- 控件风格固定为 Basic（`QT_QUICK_CONTROLS_STYLE=Basic`），避免桌面主题影响对比。
- QML 打进 Qt 资源（`quick.qrc`）；冷启动包含首次 QML 编译，再次打开使用 Qt 的 QML 磁盘缓存。

## 构建

```sh
mkdir -p build/app build/bench-quick build/bench-widgets
qmake6 -o build/app/Makefile launcher.pro CONFIG+=release
make -C build/app -j1
qmake6 -o build/bench-quick/Makefile bench/quick/bench_quick.pro CONFIG+=release
make -C build/bench-quick -j1
qmake6 -o build/bench-widgets/Makefile bench/widgets/bench_widgets.pro CONFIG+=release
make -C build/bench-widgets -j1
```

需要 Qt 6.12（Widgets、Quick、Quick Controls、Concurrent、Network、SVG）、qmake6、GCC 与 zlib；此外基准脚本需要 Python 3 的 `python-xlib` 与 `Pillow`。
Xvfb 使用工单 17 在工作区解包并验证过的二进制 `build/worktrees/ticket-17-validation/build/xvfb/start-xvfb.sh`
（可用 `BENCH_XVFB` 指向别的等价启动脚本）。游戏基线只读复用 `<repo>/build/real-test` 的 Minecraft 1.20.1 与 Java 17.0.21.1。

## 运行

所有脚本自己启动隔离的 `:85` Xvfb（1280×1024，llvmpipe），HOME/XDG 目录都在 `build/ticket-30-bench/` 下；
不打开系统桌面、不改用户数据。`:85` 由工单 17 验证可用；同一时间只跑一个桌面基准脚本（用 `flock build/spec-desktop.lock` 串行）。

```sh
# 冷启动 / 再次打开 / 恢复到可启动 / 后台刷新不阻塞（约 4 分钟）
flock build/spec-desktop.lock python3 -u bench/scripts/run_startup.py

# 下载+校验期间的真实输入反馈（约 4 分钟）
flock build/spec-desktop.lock python3 -u bench/scripts/run_interaction.py \
    --candidates widgets,quick-sw,quick-gl --trials 2

# 原生库解压期间（约 3 分钟）
flock build/spec-desktop.lock python3 -u bench/scripts/run_extract.py \
    --candidates widgets,quick-sw --profiles normal,big-natives --trials 2

# 真实 1.20.1 启动、空闲/游戏运行资源、三种窗口行为（每个模式约 1-3 分钟）
flock build/spec-desktop.lock python3 -u bench/scripts/run_game.py \
    --candidates widgets,quick-sw --modes idle,keep,hide,quit --seconds 12

# 选择/窗口偏好恢复与迟到刷新不覆盖选择的复测（约 2 分钟）
flock build/spec-desktop.lock python3 -u bench/scripts/run_select.py

# 合并最终集成后的聚焦复跑：生产 local-launcher 冷/热/恢复（写入 startup-final/）
flock build/spec-desktop.lock python3 -u bench/scripts/run_final_startup.py
# 复跑真实窗口行为（写入 game-final/，不改写基准 game/ 数据）
flock build/spec-desktop.lock env BENCH_GAME_SUBDIR=game-final \
    python3 -u bench/scripts/run_game.py --candidates widgets --modes keep,hide,quit --seconds 8
# 复跑选择恢复（写入 select-final/）
flock build/spec-desktop.lock env BENCH_SELECT_SUBDIR=select-final \
    python3 -u bench/scripts/run_select.py

# 原生库解压的直接计时（与真实/合成压缩包对照）
./build/extract-timing/extract-timing build/ticket-30-bench/extract/tmp-real \
    $(find ../real-test/game/libraries -name '*natives-linux.jar' | sort)
./build/extract-timing/extract-timing build/ticket-30-bench/extract/tmp-big \
    build/ticket-30-bench/extract/extract-game/libraries/bench/big-natives/1.0/big-natives-1.0-natives-linux.jar

# 把原始 JSONL 汇总成 markdown 表
python3 bench/scripts/summarize.py
```

原始结果、日志与截图只写到 `build/ticket-30-bench/`（已被 `.gitignore` 忽略，不提交二进制或上游游戏文件）；其中体积很小的文本 JSONL/表格/测试日志副本已提交到 `docs/evidence/ticket-30-raw/`：

- `startup/raw.jsonl`、`startup/summary.json`、`startup/logs/`
- `interaction/raw.jsonl`、`interaction/summary.json`、`interaction/runs/<candidate>/trial-XX/launcher.log`
- `extract/raw.jsonl`、`extract/summary.json`
- `game/raw.jsonl`、`game/summary.json`、`game/runs/<candidate>-<mode>-XX/`（`game-title.png`、隐藏/恢复截图与启动器日志）
- `tables.md`（`summarize.py` 生成的表格）

## 夹具与等价性

- **安装工作负载**（`scripts/fixture.py`）：生成 1.20.1 形态的本地版本 `bench-1.0`（2000 个 48 KiB 资源对象、4 MiB 客户端、8 个库、
  原生库 ZIP、资源索引、日志配置、600 个版本清单），由本地 HTTP 服务器按 12 MiB/s 限速提供。
  真实安装管线 `buildInstallPlan` + `installVersion` 从服务器取得版本/索引与全部文件并按 SHA1 校验，共约 105 MB。
  Qt 安装代码对资源对象固定使用官方 `resources.download.minecraft.net` 地址，因此夹具通过文档化的
  `DownloadFetch` 接缝只把该主机改写到本地服务器（其余下载/校验/重试逻辑与生产完全相同）；
  测试与 `launcher-cli` 也使用同一个接缝。仓库不包含任何 Mojang 文件。
- **解压工作负载**（`run_extract.py`）：`extract-game/` 通过只读符号链接复用真实 1.20.1 的 `assets/`、`libraries/` 与客户端 JAR，
  并追加一个 200×128 KiB 的原生库 ZIP（`bench:big-natives:1.0:natives-linux`），与原版 1.20.1 的 7 个 LWJGL 原生库对照。
  启动时 `GameLauncher::start` 在 GUI 线程同步调用 `extractZip`，两份界面走同一段代码。
- **真实游戏**：`build/real-test/game`（Minecraft 1.20.1）与 `build/real-test/java`（17.0.21.1）只读复用；
  自有实例、账号、窗口偏好写在每次运行的隔离 `XDG_DATA_HOME/Local Launcher/` 下，游戏存档/实例目录也在隔离目录中。
- **窗口布局与 Xvfb 限制**：该 Xvfb 的指针范围固定为 1280×1024（即使屏幕设得更大），所以首页（898×936）与版本窗口（1020×680）都映射在 `(0,0)`；
  基准用 `XRaiseWindow` 把要操作的那个窗口提到前面（真实桌面由窗口管理器完成），再注入 XTest 点击/滚轮/按键。
  `run_game.py` 只使用生产二进制或 Quick 基准二进制的真实窗口；`run_startup.py` 的冷/热/恢复/刷新用生产 `local-launcher` 与 `bench-quick`，
  后台刷新对照用 `bench-widgets` 与 `bench-quick`（两者都接受 `--fixture`）。

## 指标口径

- **首帧（first interactive paint）**：Widgets 是窗口收到首个 `QEvent::Paint` 后下一轮事件处理；Quick 是首个 `frameSwapped`
  （首帧呈现完成）后下一轮事件处理；两者都从 `main` 进入时开始计时，包含 Qt 启动。输出同一种 `xcb first interactive paint: N ms` 行。
- **就绪（restore report）**：`/apps` 首帧后必要的本地检查（客户端、库、索引、资源对象 SHA1）完成；`--measure-restore` 打印
  `restore report: ready=… at N ms`。它与后台版本清单刷新无关。
- **点击启动到可交互**：XTest 真实点击「启动游戏」；`点击→UI 变化` 是首页标题/徽章区域首次可见像素变化（含启动准备与原生库解压），
  `点击→游戏窗口` 是 `Minecraft 1.20.1` 窗口变为 viewable，`点击→标题画面` 是游戏窗口截图出现彩色标题界面（亮度 > 40 且彩色像素 > 25%）。
- **实时反馈延迟**：XTest 发送输入后，以 4 ms 轮询受影响的屏幕区域（`XGetImage` MD5）到首个像素变化的耗时；轮询分辨率约 4–10 ms。
  各动作的监视区域：滚轮→版本列表区域；点版本行→预览标题/元数据区域；点「重新检查」→首页标题区域；实例切换→实例下拉文字区域。
  注意 Widgets 下拉是独立 X 窗口，Quick 弹层在窗口内；`open_ms` 对 Quick 含 harness 探测等待，不用于对比，只比较选中后到实例文字变化的延迟。
- **资源**：按 `/proc/<pid>/stat`（utime+stime）与 `VmRSS` 采样，每 20–50 ms 一次。启动器与游戏 Java 进程分开统计；
  安装与解压工作在启动器进程的后台线程/GUI 线程内，没有独立安装子进程（vanilla 工作负载不启动安装器 Java 子进程），
  `run_interaction.py` 另起本地 HTTP 服务器进程，其开销不计入启动器。CPU% 为采样窗口内平均占单核百分比。
- **负载**：每个样本记录 `/proc/loadavg`。本次测量期间工作区有其他代理并行执行测试，负载在 17–39 之间波动（6 逻辑 CPU 的 i5-9400）；
  表里的绝对值受负载影响，不应当作该机器在空闲桌面的启动/启动耗时；候选之间按轮次交替/配对运行，并在原始记录里保留每轮负载。
