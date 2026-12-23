# 工单 30：Qt 界面方案实测与选择

2026 年 12 月 22 日在 Linux AMD64 上，用发布构建、隔离 Xvfb 与真实 Minecraft 1.20.1 比较了维护中的 Qt Widgets
界面与一个调用同一应用接口、覆盖同等操作流程的最小 Qt Quick 候选。结论：**保留 Qt Widgets 作为维护中的界面，不进行
Qt Quick 重写**；同时修正了安装期间版本列表被禁用的问题。原始样本、日志与截图只写到被忽略的
`build/ticket-30-bench/`，仓库只提交脚本、夹具生成器与这份记录。

## 环境与口径

- 设备：Intel Core i5-9400（6 逻辑 CPU）、15.7 GiB 内存、Linux 7.3.9-1-cachyos AMD64、Mesa llvmpipe 软件渲染（无硬件 GPU 可用）。
- 工具链：Qt 6.12.1（Widgets、Quick、Quick Controls、Concurrent、Network、SVG）、GCC 16.2.1、qmake6；`CONFIG+=release`，全部 `make -j1` 构建。
- 显示：工作区解包的 Xvfb 26.1.0（工单 17 验证过的二进制），`-screen 0 1280x1024x24 -nolisten tcp`，无窗口管理器；脚本优先用 `:85`，若 `:85` 已被其他进程占用则自动换下一个空闲显示号。
  该 Xvfb 的指针被限制在 1280×1024，所以首页与版本窗口都映射在 `(0,0)`，由 harness 用 `XRaiseWindow` 把要操作的窗口提到前面（真实桌面由窗口管理器完成）。不占用用户 `:0` 桌面。
- 数据：隔离 `HOME`/`XDG_DATA_HOME`/`XDG_CACHE_HOME`；自有实例（生存/创造/红石，指向只读的 `build/real-test/game/versions/1.20.1` 与 Java 17.0.21.1）与两个离线账号；真实游戏文件、Java 与实例相互只读复用，不写入 `build/real-test`。
- 负载：测量期间工作区有其他代理并行执行构建与测试，`/proc/loadavg` 为 17–39（6 逻辑 CPU）。候选按轮次交替/配对运行，每一轮都记录负载；**表中的绝对值是重负载下的值，不代表空闲桌面上的启动耗时**，只用于同条件下的相对比较。
- 构建来源：`ticket-30` 分支，代码提交 `1eef28b`（合入集成分支 `d6e50dd`（含工单 14、17、20、21、22、13、27 与 02/17 证据；modern atlas 运行信号 `7fbeded`）以及工单 30 的列表交互修正 `08a229d`）。
  基准二进制均由该提交的源码以 release 构建。

指标定义：

- **首帧**：Widgets 为首个 `QEvent::Paint` 后下一轮事件处理；Quick 为首个 `frameSwapped` 后下一轮事件处理；均从进入 `main` 起计时，含 Qt 启动。冷启动 = 空 HOME/XDG；再次打开 = 已有实例/账号与热缓存（冷/热都先各做一次不计入的预热运行以填充 Qt/QML 缓存）。
- **恢复到可启动**：首帧后的必要本地检查（客户端、库、索引、资源对象 SHA1）完成，`--measure-restore` 打出 `ready=… at N ms`。
- **实时反馈**：XTest 发送真实输入后，以 4 ms 轮询受影响区域到首个像素变化的时间；既是可感知反馈，也含 X 往返与合成开销。
- **点击启动到可交互**：XTest 点击「启动游戏」→ 首页标题区域首个可见变化（启动准备，含原生库解压）→ `Minecraft 1.20.1` 窗口 viewable → 主菜单画面出现。Xvfb 没有合成器，保持模式下 898×936 的启动器窗口会挡住 854×480 的游戏窗口，无法从 X 像素确认主菜单，因此**主菜单时点只取隐藏模式（启动器已隐藏）与完全退出模式（启动器已退出）**；保持模式记录点击→游戏窗映射、启动器保持可见与资源。主菜单判定：对未被遮挡的游戏窗口截图，亮度 35–115、彩色像素 >20%、红色主导像素 <25% 且连续两帧（红色 Mojang 启动画面约 125/0.98/0.95；主菜单约 74/0.27/0.08；首次引导页约 50/0.13/0.00）。实例预置自身 `options.txt` 跳过首次引导；截图为 `game-main-menu.png`。
- **资源**：`/proc/<pid>/stat` 与 `VmRSS` 采样（20–50 ms），启动器与游戏 Java 进程分开；游戏 Java 进程的 RSS 含 JVM 堆与 llvmpipe 渲染资源。安装/解压工作在启动器进程的后台线程或 GUI 线程内，vanilla 工作负载没有独立安装子进程；本地 HTTP 夹具服务器是单独的测量进程，不计入启动器。

## 候选方案与等价性

| 候选 | 二进制 | 说明 |
| --- | --- | --- |
| Qt Widgets | `build/app/local-launcher`（生产） | 维护中的完整界面：`Home`、`CatalogDialog` 等。窗口/游戏/空闲测试直接用它。 |
| Qt Widgets 基准驱动 | `build/bench-widgets/bench-widgets` | 为让 harness 读到真实控件位置并注入本地夹具，直接实例化同一套 `Home` 与 `CatalogDialog`；不重写界面控件。安装交互与选择恢复用它与 Quick 对照。 |
| Qt Quick 候选 | `build/bench-quick/bench-quick` | `bench/quick/Home.qml` + `quickbridge.*`，是覆盖被比较流程的最小等价实现：恢复上次实例/账号、检查、启动、三种窗口行为、600 版本长列表滚动/选择/预览、确认安装与进度、实例切换。所有业务动作调用 `src/` 中与 Widgets 相同的应用接口（`AccountStore`、`InstanceStore`、`WindowSettings`/`WindowPolicy`、`checkLocalGame`、`GameLauncher`、`loadCatalog`、`previewVersion`、`installVersion`、`extractZip`、`redactSecrets`），不重复实现安装、账号、实例或启动规则。 |

Quick 候选固定 Qt Quick Controls Basic 风格，测两种发布配置：默认 RHI/OpenGL（Xvfb 上为 llvmpipe GLX）与 `QT_QUICK_BACKEND=software` 软件后端。
它**不**实现完整产品中的微软登录、导入、Forge/Fabric/Quilt/Loader/OptiFine 窗口与实例级 Java 指定等非比较范围功能，因此不是可发布的替代界面；这一点本身也是“不必要重写”的代价之一。

安装工作负载：`bench/scripts/fixture.py` 生成 1.20.1 形态的本地版本 `bench-1.0`（2000 个 48 KiB 资源对象、4 MiB 客户端、8 个库、原生库 ZIP、资源索引、日志配置、600 个版本清单），本地 HTTP 服务器限速 12 MiB/s，真实 `buildInstallPlan` + `installVersion` 下载约 105 MB 并逐个 SHA1 校验。Qt 安装代码对资源对象固定使用官方 `resources.download.minecraft.net`，夹具通过文档化的 `DownloadFetch` 接缝只把该主机改写到本地服务器；其余下载、校验、重试与进度逻辑与生产一致（测试与 `launcher-cli` 也使用同一接缝）。仓库不含任何 Mojang 文件。

解压工作负载：`extract-game/` 以符号链接只读复用真实 1.20.1 的 `assets/`、`libraries/` 与客户端 JAR，并追加一个 200 × 128 KiB 的原生库 ZIP（约 26 MB，SHA1 按实际内容声明）；与原版 1.20.1 的 7 个 LWJGL 原始原生库对照。启动时 `GameLauncher::start` 在 GUI 线程同步调用 `extractZip`，两份界面走同一段代码。

## 实测结果

### 冷启动：空 HOME/XDG，首次打开到首页首帧

| 候选 | n | 中位 ms | 均值 ms | 最小 ms | 最大 ms | 负载均值 |
| --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets（生产 local-launcher） | 5 | 490.0 | 682.2 | 208.2 | 1769.1 | 28.2 |
| Qt Quick software 后端 | 5 | 573.2 | 612.4 | 342.4 | 1125.2 | 28.2 |
| Qt Quick 默认 RHI/OpenGL | 5 | 1380.0 | 1492.6 | 1295.2 | 2026.2 | 28.2 |

### 再次打开：已有实例/账号与热缓存，到首页首帧

| 候选 | n | 中位 ms | 均值 ms | 最小 ms | 最大 ms | 负载均值 |
| --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets（生产 local-launcher） | 6 | 482.1 | 507.3 | 232.0 | 905.9 | 27.2 |
| Qt Quick software 后端 | 6 | 676.7 | 680.2 | 406.2 | 921.5 | 27.0 |
| Qt Quick 默认 RHI/OpenGL | 6 | 1233.5 | 1360.6 | 992.3 | 1914.3 | 27.2 |

### 恢复到可启动：首帧 + 必要本地检查完成

| 候选 | n | 中位 ms | 均值 ms | 最小 ms | 最大 ms | 负载均值 |
| --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets（生产 local-launcher） | 3 | 1116.3 | 1027.0 | 524.4 | 1440.2 | 27.7 |
| Qt Quick software 后端 | 3 | 894.2 | 801.9 | 333.0 | 1178.5 | 28.0 |
| Qt Quick 默认 RHI/OpenGL | 3 | 2801.8 | 3399.2 | 1974.2 | 5421.5 | 28.4 |

| 候选 | n | 就绪中位 ms | 就绪均值 ms | 最小 ms | 最大 ms | ready |
| --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets（生产 local-launcher） | 3 | 10658.7 | 10445.3 | 9747.6 | 10929.6 | True |
| Qt Quick software 后端 | 3 | 7774.4 | 8731.8 | 7238.3 | 11182.7 | True |
| Qt Quick 默认 RHI/OpenGL | 3 | 9357.4 | 8823.0 | 4693.2 | 12418.2 | True |

### 后台刷新（清单立即返回）恢复到可启动

| 候选 | n | 首帧中位 ms | 就绪中位 ms | 就绪/版本 | 刷新后状态 | 负载 |
| --- | --- | --- | --- | --- | --- | --- |
| Qt Quick software 后端 | 1 | 1392.6 | 7980.9 | True | 未记录 | 31.2 |
| Qt Widgets 基准驱动（Home/CatalogDialog） | 1 | 841.0 | 8921.0 | True | 未记录 | 30.6 |

### 后台刷新（清单延迟 4 s）恢复到可启动

| 候选 | n | 首帧中位 ms | 就绪中位 ms | 就绪/版本 | 刷新后状态 | 负载 |
| --- | --- | --- | --- | --- | --- | --- |
| Qt Quick software 后端 | 2 | 2400.9 | 12180.9 | True | 文件检查通过/本地文件检查通过; 文件检查通过/本地文件检查通过 | 29.0,28.2 |
| Qt Widgets 基准驱动（Home/CatalogDialog） | 2 | 1046.0 | 7517.5 | True | 文件检查通过/本地文件检查通过; 文件检查通过/本地文件检查通过 | 30.9,30.1 |

### 同轮配对差（cold，Widgets − 其它）

| 轮次 | 候选 | 对比 Widgets 首帧差 ms |
| --- | --- | --- |
| 0 | Qt Quick software 后端 | 1118.9 |
| 0 | Qt Quick 默认 RHI/OpenGL | -257.1 |
| 1 | Qt Quick software 后端 | -191.0 |
| 1 | Qt Quick 默认 RHI/OpenGL | -997.8 |
| 2 | Qt Quick software 后端 | -134.2 |
| 2 | Qt Quick 默认 RHI/OpenGL | -1087.0 |
| 3 | Qt Quick software 后端 | 190.4 |
| 3 | Qt Quick 默认 RHI/OpenGL | -784.8 |
| 4 | Qt Quick software 后端 | -635.2 |
| 4 | Qt Quick 默认 RHI/OpenGL | -925.0 |

### 同轮配对差（warm，Widgets − 其它）

| 轮次 | 候选 | 对比 Widgets 首帧差 ms |
| --- | --- | --- |
| 0 | Qt Quick software 后端 | -134.7 |
| 0 | Qt Quick 默认 RHI/OpenGL | -568.9 |
| 1 | Qt Quick software 后端 | -47.2 |
| 1 | Qt Quick 默认 RHI/OpenGL | -721.9 |
| 2 | Qt Quick software 后端 | -404.6 |
| 2 | Qt Quick 默认 RHI/OpenGL | -1553.6 |
| 3 | Qt Quick software 后端 | 63.7 |
| 3 | Qt Quick 默认 RHI/OpenGL | -203.0 |
| 4 | Qt Quick software 后端 | -340.4 |
| 4 | Qt Quick 默认 RHI/OpenGL | -1100.3 |
| 5 | Qt Quick software 后端 | -174.2 |
| 5 | Qt Quick 默认 RHI/OpenGL | -972.4 |

### 同轮配对差（restore，Widgets − 其它）

| 轮次 | 候选 | 对比 Widgets 首帧差 ms |
| --- | --- | --- |
| 0 | Qt Quick software 后端 | 191.4 |
| 0 | Qt Quick 默认 RHI/OpenGL | -1449.7 |
| 1 | Qt Quick software 后端 | 546.0 |
| 1 | Qt Quick 默认 RHI/OpenGL | -1361.7 |
| 2 | Qt Quick software 后端 | -62.2 |
| 2 | Qt Quick 默认 RHI/OpenGL | -4305.2 |

### 安装工作负载

夹具：2000 个资源对象 × 49152 B + 客户端/库/原生库/日志，共 100.3 MB；本地 HTTP 服务器限速 12.0 MB/s；600 个版本的长列表。

| 候选 | 尝试 | 安装耗时 ms（中位/范围） | 启动器 RSS 峰值 kB | RSS 均值 kB | 启动器 CPU 秒（中位/范围） | 下载跨度 ms（中位/范围） | 负载 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets 基准驱动 | 2 | 13670.2（11740.1–15600.3） | 89252 | 74898.6 | 3.5（3.4–3.7） | 21184.4（16804.4–25564.4） | 26.6,26.9 |
| Qt Quick software 后端 | 2 | 12708.5（12000.1–13417.0） | 96548 | 72909.9 | 3.2（3.0–3.5） | 19319.5（16144.3–22494.6） | 28.8,28.4 |
| Qt Quick 默认 RHI/OpenGL | 2 | 13251.9（12015.6–14488.2） | 283276 | 233384.5 | 4.3（4.2–4.4） | 19322.0（18455.1–20188.8） | 30.6,25.6 |

### 下载/校验期间的实时输入反馈（XTest 真实输入 → 可见像素变化）

| 候选 | 动作 | n | 中位 ms | 均值 ms | 最小 ms | 最大 ms | 超时 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets 基准驱动 | 滚轮滚版本列表 | 6 | 15.8 | 20.3 | 4.6 | 62.5 | 0 |
| Qt Widgets 基准驱动 | 点击另一版本行（预览区变化） | 6 | 74.0 | 90.2 | 52.4 | 205.8 | 0 |
| Qt Widgets 基准驱动 | 点击「重新检查」按钮 | 2 | 217.3 | 217.3 | 31.8 | 402.8 | 0 |
| Qt Quick software 后端 | 滚轮滚版本列表 | 6 | 81.0 | 74.4 | 53.4 | 87.8 | 0 |
| Qt Quick software 后端 | 点击另一版本行（预览区变化） | 6 | 19.3 | 19.1 | 7.6 | 35.7 | 0 |
| Qt Quick software 后端 | 点击「重新检查」按钮 | 2 | 20.8 | 20.8 | 20.1 | 21.4 | 0 |
| Qt Quick 默认 RHI/OpenGL | 滚轮滚版本列表 | 6 | 77.0 | 108.3 | 32.4 | 254.1 | 0 |
| Qt Quick 默认 RHI/OpenGL | 点击另一版本行（预览区变化） | 5 | 165.9 | 183.7 | 38.2 | 307.2 | 1 |
| Qt Quick 默认 RHI/OpenGL | 点击「重新检查」按钮 | 2 | 192.2 | 192.2 | 172.8 | 211.6 | 0 |

实例切换（打开下拉并选中下一实例）：

| 候选 | n | 全部切换成功 | 弹层出现/发现 ms 中位 | 选中→列表文字变化 ms 中位 |
| --- | --- | --- | --- | --- |
| Qt Widgets 基准驱动 | 6 | 是 | 118.5 | 3.9 |
| Qt Quick software 后端 | 6 | 是 | 540.9 | 1.9 |
| Qt Quick 默认 RHI/OpenGL | 6 | 是 | 538.8 | 1.2 |

说明：Widgets 的下拉是独立 X 窗口，Quick 的弹层在窗口内，harness 对弹层的发现方式不同；`open_ms_med` 对 Quick 含 harness 的 0.5 s 探测等待，不可直接比较，只作条件记录；选中后到实例文字变化的延迟才是同口径反馈。

### 解压（原生库）期间

合成大原生库压缩包 26236422 字节（200 × 128 KiB 条目）加在真实 1.20.1 布局上；原版 1.20.1 的 7 个 LWJGL 原生库作为对照。

| 候选 | 工作负载 | n | 点击启动→首个可见界面变化 ms | 注入点击→目录窗出现 ms | 负载 |
| --- | --- | --- | --- | --- | --- |
| Qt Widgets 生产界面 | 原版 1.20.1 | 2 | 444.4 | 615.5 | 26.7,27.4 |
| Qt Widgets 生产界面 | 追加 25 MiB 原生库压缩包 | 2 | 368.1 | 422.9 | 26.5,27.3 |
| Qt Quick software 后端 | 原版 1.20.1 | 2 | 712.0 | 658.5 | 26.2,28.7 |
| Qt Quick software 后端 | 追加 25 MiB 原生库压缩包 | 2 | 617.6 | 586.4 | 27.7,27.8 |

### 原生库解压直接计时（`extract-timing`，各 5 次）

```
extract: archives=7 files=18 bytes=3108191 ms=80.75 errors=none
extract: archives=7 files=18 bytes=3108191 ms=36.58 errors=none
extract: archives=7 files=18 bytes=3108191 ms=20.82 errors=none
extract: archives=7 files=18 bytes=3108191 ms=22.79 errors=none
extract: archives=7 files=18 bytes=3108191 ms=32.43 errors=none
extract: archives=1 files=200 bytes=26214400 ms=75.71 errors=none
extract: archives=1 files=200 bytes=26214400 ms=27.24 errors=none
extract: archives=1 files=200 bytes=26214400 ms=26.11 errors=none
extract: archives=1 files=200 bytes=26214400 ms=24.45 errors=none
extract: archives=1 files=200 bytes=26214400 ms=25.90 errors=none
```

真实 1.20.1 的 7 个 LWJGL 原生库（3.1 MB，18 个文件）中位 32.4 ms（20.8–80.8 ms）；追加的 26.2 MB 原生库压缩包（200 个文件）中位 26.1 ms（24.4–75.7 ms）。两次都通过启动路径使用的同一个 `extractZip`，且在解压前清空目标目录。

### 真实 Minecraft 1.20.1：点击启动到可交互、三种窗口行为

| 候选 | 模式 | 首帧 ms | 就绪 ms | 点击→UI变化 ms | 点击→游戏窗 ms | 点击→主菜单 ms | 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets（生产 local-launcher） | 窗口保持（keep） | 982.6 | 9276.5 | 238.0 | 26145.1 | — | 运行中可见=True |
| Qt Widgets（生产 local-launcher） | 隐藏后恢复（hide-until-exit） | 1006.8 | 7550.4 | 68.8 | 22565.1 | 37175.6 | 隐藏@32786.5 ms；恢复@50747.4 ms；恢复=True |
| Qt Widgets（生产 local-launcher） | 完全退出（quit-on-success） | 1044.1 | 7147.1 | 0.3 | 23878.7 | 27252.5 | 启动器退出@8348.3 ms code=0 残留进程=False 残留窗口=False 游戏存活=True 游戏窗=True |
| Qt Quick software 后端 | 窗口保持（keep） | 1844.5 | 11452.5 | 301.4 | 26007.6 | — | 运行中可见=True |
| Qt Quick software 后端 | 隐藏后恢复（hide-until-exit） | 1231.0 | 8093.6 | 121.7 | 21145.1 | 33785.7 | 隐藏@29868.0 ms；恢复@46605.3 ms；恢复=True |
| Qt Quick software 后端 | 完全退出（quit-on-success） | 1295.6 | 8129.4 | 86.7 | 18845.2 | 21221.0 | 启动器退出@6675.4 ms code=0 残留进程=False 残留窗口=False 游戏存活=True 游戏窗=True |

主菜单检测：隐藏/退出模式下启动器窗口不可见或已退出，对不被遮挡的游戏窗口截图，按亮度 35–115、彩色像素 >20%、红色主导像素 <25% 且连续两帧判定主菜单（区分红色 Mojang 启动画面与首次引导页）；实例预置 options.txt 跳过首次引导。保持模式在无合成器的 Xvfb 上启动器窗口遮住 854×480 游戏窗口，无法从 X 像素采样主菜单，只记录点击→游戏窗映射、启动器保持可见与资源；主菜单可交互截图由隐藏/退出模式覆盖。


### 空闲与游戏运行期间资源（各自进程，采样 12 s）

| 候选 | 模式 | 进程 | RSS 均值 kB | RSS 峰值 kB | CPU 秒 | 占单核 % | 负载 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Qt Widgets（生产 local-launcher） | 首页空闲 | 启动器 | 44553 | 44952 | 0.00 | 0.0 | 17.7,23.7,26.3 |
| Qt Widgets（生产 local-launcher） | 游戏运行·窗口保持 | 启动器 | 20416 | 21804 | 0.04 | 0.3 | 20.4,20.6,23.7 |
| Qt Widgets（生产 local-launcher） | 游戏运行·窗口保持 | 游戏（Java） | 847212 | 1054476 | 11.11 | 92.6 | 20.4,20.6,23.7 |
| Qt Widgets（生产 local-launcher） | 游戏运行·启动器隐藏 | 启动器 | 14133 | 15124 | 0.00 | 0.0 | 23.1,21.4,23.7 |
| Qt Widgets（生产 local-launcher） | 游戏运行·启动器隐藏 | 游戏（Java） | 938832 | 1059408 | 6.89 | 57.4 | 23.1,21.4,23.7 |
| Qt Quick software 后端 | 首页空闲 | 启动器 | 30549 | 77812 | 0.02 | 0.2 | 16.7,23.1,26.0 |
| Qt Quick software 后端 | 游戏运行·窗口保持 | 启动器 | 19474 | 20424 | 0.04 | 0.3 | 22.1,20.9,23.7 |
| Qt Quick software 后端 | 游戏运行·窗口保持 | 游戏（Java） | 1037941 | 1213932 | 13.53 | 112.8 | 22.1,20.9,23.7 |
| Qt Quick software 后端 | 游戏运行·启动器隐藏 | 启动器 | 21557 | 23012 | 0.02 | 0.2 | 20.8,21.0,23.4 |
| Qt Quick software 后端 | 游戏运行·启动器隐藏 | 游戏（Java） | 977122 | 1137848 | 11.10 | 92.5 | 20.8,21.0,23.4 |

说明：空闲/运行时窗口可见性、隐藏与恢复、退出后残留进程等字段见上表备注与 raw.jsonl；资源只统计各自进程的 /proc 采样，不含 Xvfb 与 llvmpipe 的系统开销。

## 选择与取舍

**保留 Qt Widgets。** 依据：

1. **没有一项被比较的指标显示 Qt Quick 一致更快。** 启动到首页：Widgets 冷/热首帧中位 490/482 ms，Quick 软件后端 573/677 ms，Quick 默认 OpenGL 1380/1234 ms。按同一 `round` 的首帧 `paint_ms` 直接配对（原始数据 `docs/evidence/ticket-30-raw/startup-raw.jsonl`，差值 Widgets − Quick，负值表示 Widgets 更快）：冷启动 5 轮中 **Widgets 3 轮更快、Quick 软件后端 2 轮更快**（逐轮差：+1118.9、−191.0、−134.2、+190.4、−635.2 ms；Widgets 首轮 1769 ms 拉高均值，中位仍为 Widgets 490 vs 573 ms），Quick 默认 OpenGL 0/5；再次打开 6 轮中 **Widgets 5 轮更快**（Quick 软件仅第 3 轮更快；逐轮差 −134.7、−47.2、−404.6、+63.7、−340.4、−174.2 ms；中位 482 对 677 ms），Quick 默认 OpenGL 0/6。默认 OpenGL 两项都慢约 0.75–0.9 s。此前记录的“Quick 软件冷启动 4/5 轮更快”与原始数据不符，已按上述口径更正。
2. **内存与资源：** 空闲 RSS 峰值 Widgets 45 MB、Quick 软件 78 MB；安装负载下 Quick 默认 OpenGL 峰值 283 MB（Widgets 89 MB、Quick 软件 97 MB），是明显的低配风险。游戏运行期间两者启动器都低于 25 MB（保持时 20.4 对 19.5 MB，隐藏时 14.1 对 21.6 MB），差异不构成选型理由；游戏 Java 进程与界面方案无关。
3. **安装下载/校验期间交互各有快慢：** 滚轮滚动 Widgets 中位 16 ms、Quick 软件 81 ms；版本行点击 Widgets 74 ms、Quick 软件 19 ms；两套界面都没有阻塞/超时（Quick 默认 OpenGL 有一次行点击超时）。没有一方在全部交互上占优，而 Widgets 的列表滚动明显更直接（原生 QTreeWidget 滚动条）且已实现全部产品交互。
4. **窗口行为不是区分因素：** 三种窗口偏好与后台刷新不阻塞在两种界面上都成立；真实游戏启动耗时由游戏/Java/llvmpipe 主导，框架差异淹没在负载波动里。
5. **维护成本：** 现有 `Home`（`src/home.cpp`，约 1500 行）与完整功能（安装、加载器、OptiFine、导入、微软登录、实例/Java 管理）已在 Widgets 上实现并通过全套自动化测试；改成 Quick 需要重写这些窗口并重新处理实例/账号/Java/加载器流程。Quick 候选证明“同一应用接口可以驱动 Qt Quick”，但实测没有给出足以抵偿重写的收益。

**低占用优化保留原有行为：** 首帧后自动检查、延迟 1200 ms 的后台清单刷新、KDE 通用主题回退（`QT_QPA_PLATFORMTHEME=generic`）都保留在 `src/main.cpp`；真实 1.20.1 的隐藏/恢复与完全退出路径仍由 `WindowPolicy` 在取得运行信号后驱动，工单 17 的 modern atlas 运行信号保持不变。

**安装期间列表交互修正（`08a229d`）：** 原 `CatalogDialog::installSelected` 在安装时把版本树与筛选器整块禁用，预览刷新还会清掉 `installStatus` / 隐藏安装按钮，导致“下载时滚动长列表、改选查看”实际不可能。修正后：

- 安装期间版本树与筛选器保持可用，可滚轮/点击改选查看预览；
- 只禁用「安装此版本」按钮（文本保持「正在安装…」），预览返回不再覆盖安装进度；
- 安装仍按开始时选定的版本清单完成，`finishInstall` 后恢复按钮并照常把首页接到新安装版本。

TDD：`tst_home::homepageStaysResponsiveWhileAnotherInstallRuns` 新增断言——下载被挡在后台时，对版本树发送真实鼠标点击（选中另一行）与滚轮事件（滚动条位置改变），安装按钮保持禁用且文字仍含「正在安装」，安装进度不被预览刷新清空，放开下载后安装照常完成；先以旧代码确认失败（`tree->isEnabled()` 为 false），再修正通过。

## 选定界面的复测与选择恢复

- 真实游戏 1.20.1（窗口保持、隐藏后恢复、完全退出各一次，生产 `local-launcher`）与 Quick 候选对照，均在 Xvfb + llvmpipe 上运行；结果见上表。三种偏好都满足：
  - 保持：游戏运行采样期间与游戏关闭后启动器窗口均保持映射，进程存活，关窗口后正常退出（退出码 0）；Xvfb 上启动器遮挡游戏窗口，主菜单不在此模式采样（工单 17/18 已有保持模式的真实主菜单截图）。
  - 隐藏：游戏运行采样期间启动器窗口不可见（`map_state` 为未映射），启动器隐藏后截图确认游戏主菜单（Widgets 亮度 71.2、彩色 0.27、红色主导 0.08；Quick 73.7/0.28/0.08），游戏正常关闭后恢复可见；
  - 完全退出：取得运行信号后启动器退出（退出码 0，无残留进程、无残留窗口），游戏进程与 `Minecraft 1.20.1` 窗口在启动器退出后仍存活并进入主菜单（Widgets 73.6/0.27/0.08；Quick 74.8/0.27/0.08），正常关闭游戏后游戏进程退出。
- 启动失败/提前退出在三种偏好下保留窗口与脱敏诊断、运行信号只认现代版本图块图集行（工单 17 的 `7fbeded`）沿用其测试（`tst_launch`、`tst_home`、`tst_window`），本次未改动这部分语义；真实窗口生命周期验收见 [工单 17 证据](ticket-17-window-lifecycle.md)。
- 后台刷新不阻塞：见上表“后台刷新”两行——用 `bench-widgets`/`bench-quick` 把清单响应延迟 4 s（`--fixture` + `--manifest-delay-ms 4000`），恢复到可启动仍完成（ready=true，首帧与就绪与立即返回的对照在同一负载量级），刷新结束后状态仍为「文件检查通过 / 本地文件检查通过」，未被迟到的刷新改写。
- 选择与窗口偏好在基准之后复测（`bench/scripts/run_select.py`，Widgets 基准驱动与 Quick 软件后端各一遍）：重启恢复上次实例（survival）、离线账号 Steve、窗口偏好「保持原样」与游戏目录；通过真实下拉把实例切到 creative 后自动检查通过；在 6 s 延迟的后台清单刷新结束后，所选实例、就绪状态与游戏目录都未被覆盖；通过真实下拉把窗口偏好改为「成功后隐藏」并写入 `window.json`；重启后恢复 creative、隐藏偏好与 Steve，全部检查为真。
- 生产 `local-launcher` 的恢复计时（`run_startup.py` 的 restore 组）：ready=true、version=1.20.1、Java 17.0.21.1，首帧与就绪时点见上表；重负载下就绪中位约 7.8–10.7 s（工单 18 的空闲记录约 1.14 s），随负载变化明显，未为检查加缓存或跳过校验。

## 合并最终集成后的复跑

基准与首次复测在 `ticket-30` 的 `1eef28b`（合入集成点 `d6e50dd`）上进行。之后集成分支前进到 `60961e5`（并入 09 锁定来源与临时补件、10 续传与安装恢复，以及事务性原生库解压、`CatalogDialog` 恢复界面与首页下载源选择）。本分支把它合入为 `6d87e0b`；冲突只在 `src/catalogdialog.cpp`（重新施加「安装期间列表保持可交互」修正并保留新增恢复界面）与 `docs/spec-status.md`，`README.md`/`tests/tst_home.cpp` 自动合并。合并后以 `-j1` 重建发布程序与基准程序，并在该树上复跑：

- **全量自动化**：20 个套件全部通过，共 452 项通过、1 项跳过（`tst_importzip` 需要真实实验版包/网络的可选用例）、0 失败：`readiness 37 · gameruntime 21 · catalog 15 · launch 23 · download 45 · java 22 · install 37 · zip 11 · accounts 8 · auth 24 · window 13 · instances 14 · import 13 · importzip 16（+1 跳过） · layers 8 · quilt 22 · fabric 22 · forge 24 · optifine 22 · home 55`。其中 `tst_home` 包含本工单新增的安装期间真实点击/滚轮用例。
- **快速启动**（生产 `local-launcher`，合并树，load 13.4–13.6；测试并行仍占 CPU）：冷启动首帧 1644.8（首次冷页缓存）/ 213.3 / 162.2 ms；再次打开 167.9 / 172.7 / 171.1 ms；恢复到可启动：首帧 158.4 / 333.1 ms，就绪 4409.9 / 3905.9 ms，`ready=true`、`version=1.20.1`。与工单 18 的空闲基线（首帧约 116–143 ms、就绪约 1.14 s）相比未发现回退；就绪时间仍随负载变化。
- **三种窗口偏好**（生产 `local-launcher`，真实 1.20.1，合并树，load 21.2–25.1；`game-final/raw.jsonl`）：
  - 保持：点击启动→游戏窗 21.9 s；采样期间与游戏关闭后启动器窗口保持映射；启动器退出码 0、无残留；
  - 隐藏：点击启动→游戏窗 29.1 s；启动器 41.5 s 时不可见；隐藏后主菜单截图 73.6/0.27/0.08；游戏正常关闭后启动器恢复映射（57.5 s）；退出码 0；
  - 完全退出：启动器 10.4 s 退出（码 0、无残留进程/窗口）；游戏窗口与进程继续存活并在 32.8 s 显示主菜单（70.0/0.27/0.08），关闭游戏后游戏进程退出。
- **选择/偏好恢复**（`run_select.py`，合并树）：Widgets 基准驱动与 Quick 软件后端各一遍，全部检查为真（恢复实例/账号/偏好；真实下拉切换实例后自动检查通过；6 s 延迟的后台刷新不覆盖新选择；偏好写入并在重启后恢复）。
- 基准程序在合并树上也已重建（`bench-quick`、`bench-widgets` 适配新的 `DownloadFetch`/`DownloadSourcePolicy` 接口）；上面的基准表仍来自 `1eef28b`（09/10 合入前）。合并的 09/10 改动集中在下载源锁定/续传/安装恢复、原生库事务解压与目录恢复界面，不改变 Qt 界面框架、首帧路径与窗口策略；最终复跑确认行为保持一致。

## 启动准备移出界面线程后的复测

本工单的「解压」记录显示原生库解压在启动器 GUI 线程同步执行：点击启动后要等启动准备结束才出现反馈（负载 26–29 下约 0.4–0.9 s）。后续 `launch-preparation` 分支把启动准备拆成纯值结果 `prepareLaunch()` 并在后台线程运行；`Home` 用 `QFutureWatcher`、取消令牌与代次只接受当前请求的结果，`GameLauncher::beginPreparation()` / `startPrepared()` 仍在拥有 `QProcess` 的线程创建进程并处理 `started` / `finished` / `errorOccurred`，CLI 与启动模块测试继续使用同步 `GameLauncher::start()`。准备失败不会创建进程，实例原有原生库与存档保持不变；改选版本/实例/账号或关闭窗口会取消在途准备并清理暂存。旧版 `Starting up SoundSystem...` 运行信号（工单 15）、现代图块图集信号（工单 17）、加载器分派与依赖库选择（工单 23/25）以及窗口策略均保持不变。

### 自动化（Linux AMD64，Qt 6.12.1，offscreen，O2 测试构建，`-j1`）

- 合并稳定集成 `3cd03b7`（含 15/23/24/25/26/30/35 与 QA）后全量 24 套测试：**548 项通过、1 项跳过（`tst_importzip` 可选真实材料）、0 失败**；`tst_home` 72 项、`tst_launch` 29 项。
- `tst_home` 新增 5 项（当前共 72 项，全通过）：
  - 可控阻塞的启动准备：点击后 1–8 ms 进入「准备启动」；准备被阻塞 300 ms 期间 10 ms 心跳触发 26–28 次、最大间隔 12–31 ms，真实鼠标点击输入控件并切换窗口偏好 0–1 ms 返回；重复点击只产生 1 次准备。
  - 准备失败（原生库压缩包损坏）：保留旧原生库与存档，窗口保持可见且无 Hide/Quit 意图，显示脱敏诊断；修复压缩包后重试成功并换入新原生库、旧存档不变。
  - 阻塞中销毁 Home：0–3 ms 返回；取消后工作线程收尾但不启动进程，旧原生库/存档不变，无 `.new`/`.old` 残留。
  - 准备中改选账号：旧结果作废且不启动进程，重新启动使用新身份与 UUID。
  - 真实 32 MiB / 256 条目 stored ZIP 原生库解压（无阻塞接缝）：点击后 1–4 ms 进入「准备启动」，事件循环在准备期间继续处理（点击→运行信号 61–214 ms，心跳最大间隔 12–31 ms）。
- `tst_launch` 新增 1 项（当前共 29 项，全通过）：多条目原生库解压期间置位取消令牌，逐条目停止并清理 `.new`，旧原生库与存档不变，不创建进程。原有同步启动、运行信号、架构/转译、旧版资源与失败保留用例全部通过。

### 真实 Minecraft 1.20.1（生产 `local-launcher`，独立 Xvfb :83，Mesa llvmpipe）

环境与工单 30 相同（Linux AMD64、Qt 6.12.1 发布构建），使用隔离 `HOME`/`XDG_*`，只读复用 `build/real-test/game` 的 1.20.1 与 Java 17.0.21.1；游戏实例与原生库写入隔离的应用数据目录。脚本用 AT-SPI 找到真实控件、用 XTEST 在隔离显示上点击「启动游戏」，并对徽标/标题区域做 4 ms 像素轮询记录首个可见变化；负载 4.9–10.8。7 次有效启动（合并前后分 4 批；最终 HEAD 两次）结果：

| 指标 | 结果 |
| --- | --- |
| 点击→首个可见界面变化（徽标/标题像素变化） | 25.0–213.0 ms；最终 HEAD 两次 48.8 / 37.0 ms |
| 点击处理返回 | 0.3–2.8 ms |
| 观察到「准备启动」/「启动中」 | 「准备启动」66.4–152.1 ms（仅部分样本捕捉到）；「启动中」54.8–899.1 ms（AT-SPI 轮询约 10–20 ms 分辨率，首次样本 899.1 ms；部分启动过快未捕捉到准备阶段） |
| 点击→真实游戏窗口 / 「游戏运行中」 | 8.66–15.67 s（由游戏与 llvmpipe 主导） |
| 关闭游戏窗口后 | 启动器保持映射与进程存活；「游戏已退出」；随后关窗正常退出，无残留 |

7 次均到达游戏窗口并报告运行信号，截图内容为首次启动的辅助功能引导页（亮度 49.6、彩色 0.13、红色主导 0.00，符合工单 30 的引导页特征；隔离实例未预置 `options.txt`，本次未进入主菜单）。与工单 30 在负载 26–29 下 368–444 ms 才出现首个可见变化相比，点击反馈不再等待版本解析与原生库解压；负载不同，只作方向性对比。原始记录与截图在 `build/real-evidence/`（已忽略）。

### 尚未覆盖

- 真实 1.20.1 之外版本与加载器的异步启动实测未重复；旧版/加载器启动路径沿用 15/23/25 的同步启动回归，共用同一 `prepareLaunch` 与 `startPrepared` 逻辑。
- Windows/macOS/Wayland、真实桌面合成器与硬件 GPU 未测；Xvfb 无窗口管理器，焦点/置前语义同工单 17 限制。
- 真实 1.20.1 这次只验证到游戏窗口与运行信号（引导页），未点击进入主菜单或世界；主菜单可交互证据沿用工单 17/18/30。

## 未验证与限制

- 只在本机 Linux AMD64 + Xvfb + llvmpipe 上比较；未在 Windows、macOS、ARM64、真实 Wayland/X11 合成器或硬件 GPU 上比较启动/内存/交互。Xvfb 无窗口管理器，焦点、置前、任务栏等窗口管理语义未验证（工单 17 已记录同一限制）。
- 测量在负载 17–39 的共享机器上进行，负载导致绝对值偏大且波动（例如 Widgets 冷启动 208–1769 ms、Quick 默认 1295–2026 ms）；冷启动按轮配对 Widgets 3/5 更快（Quick 软件 2/5，首轮 Widgets 1769 ms 拉高均值），中位与多数配对方向一致，但个别轮次 Quick 更快且差异约 0.1–1.1 s，只作本次条件下的相对表现，不是产品性能承诺。空闲桌面上的工单 18 基线（首帧约 116–143 ms）见 `docs/spec-status.md`。
- “解压期间”用追加 26 MB 原生库压缩包的合成负载与真实原生库直接计时；`extractZip` 直接计时为 3.1 MB/7 个真实原生库 21–81 ms、26 MB 合成包 24–76 ms（各 5 次）。本次负载 26–29 下，点击启动→首个可见 UI 变化的中位数：Widgets 原版 444 ms、追加压缩包 368 ms；Quick 软件后端 712 ms、618 ms，压缩包没有带来可分辨的增加；注入点击在两种情况下都等到启动准备结束才得到反馈（约 0.4–0.9 s）。解压成本小于重负载下启动准备的波动，无法干净分离，且两套界面共用同一同步实现，不是 Qt Widgets/Quick 的选择能改变的部分。
- 安装交互用本地限速夹具替代真实外网下载；真实 1.20.1 首次下载→启动的路径沿用工单 05/18 的证据，本工单没有在真实外网带宽下重复。
- 真实游戏“可交互”在本工单的计时中只以主菜单画面出现并完成窗口关闭为准（**仅截图到主菜单，不是游戏内点击交互证据**）；未进入世界，未操作菜单按钮（工单 17/18 的“Continue”点击证据仍然有效，本工单在 llvmpipe 抢占下未重复点击；游戏内点击交互证据见工单 22/28 的 Forge/OptiFine 菜单点击与工单 33 的 Singleplayer → Create New World）。保持模式在 Xvfb 上的主菜单被启动器遮挡，未采到像素；隐藏模式恢复瞬间的 `launcher-restored.png` 在重绘前截取为黑屏，恢复以 `map_state` 变回可映射、进程存活与之后正常关闭为准（工单 17 有恢复后的窗口截图）。
- Quick 候选是最小等价原型，**“同等功能”仅指参与比较的流程**（恢复选择、检查、启动、窗口行为、长列表、实例切换、安装进度）；它未实现微软登录、导入、加载器、OptiFine、实例级 Java 等非比较范围功能，不是完整功能等价或可发布替代界面。Quick 的实例下拉弹层在窗口内，Widgets 是独立 X 窗口，两者的弹层发现方式不同，`open_ms` 不可直接比较，只比较选中后的实例文字变化延迟。
- 资源采样只覆盖启动器进程与游戏 Java 进程，不含 Xvfb/llvmpipe 的系统级开销；安装是进程内线程，没有独立安装子进程（对需要安装器子进程的 Forge/NeoForge 等负载未单独拆分）。
- 本轮没有做额外调优（如复用输入/渲染缓存）；数据只支持“不重写为 Qt Quick”。

## 复现

```sh
# 构建（在 ticket-30 工作树，-j1）
mkdir -p build/app build/bench-quick build/bench-widgets build/extract-timing
qmake6 -o build/app/Makefile launcher.pro CONFIG+=release && make -C build/app -j1
qmake6 -o build/bench-quick/Makefile bench/quick/bench_quick.pro CONFIG+=release && make -C build/bench-quick -j1
qmake6 -o build/bench-widgets/Makefile bench/widgets/bench_widgets.pro CONFIG+=release && make -C build/bench-widgets -j1
qmake6 -o build/extract-timing/Makefile bench/extract_timing/extract_timing.pro CONFIG+=release && make -C build/extract-timing -j1

# 运行（脚本自己启动隔离 Xvfb；串行使用共享桌面锁）
flock build/spec-desktop.lock python3 -u bench/scripts/run_startup.py
flock build/spec-desktop.lock python3 -u bench/scripts/run_interaction.py --candidates widgets,quick-sw,quick-gl --trials 2
flock build/spec-desktop.lock python3 -u bench/scripts/run_extract.py --candidates widgets,quick-sw --profiles normal,big-natives --trials 2
flock build/spec-desktop.lock python3 -u bench/scripts/run_game.py --candidates widgets,quick-sw --modes idle,keep,hide,quit --seconds 12
flock build/spec-desktop.lock python3 -u bench/scripts/run_select.py
python3 bench/scripts/summarize.py
```

原始结果写入 `build/ticket-30-bench/`（`startup/raw.jsonl`、`interaction/raw.jsonl`、`extract/raw.jsonl`、`extract/timing.txt`、`game/raw.jsonl`、`select/raw.jsonl`、`startup-final/`、`game-final/`、`select-final/` 以及各次运行日志与截图；`build/` 已被忽略，不提交二进制或上游文件）。其中体积很小的**文本原始结果副本**已提交到 [`docs/evidence/ticket-30-raw/`](ticket-30-raw/)：`startup-raw.jsonl`、`interaction-raw.jsonl`、`extract-raw.jsonl`、`extract-timing.txt`、`game-raw.jsonl`、`select-raw.jsonl`、`startup-final-raw.jsonl`、`game-final-raw.jsonl`、`select-final-raw.jsonl`、`tables.md`、`tests-run.log`（每轮负载与逐次延迟都在 JSONL 中）。夹具、指标口径与脚本说明见 [bench/README.md](../../bench/README.md)。
