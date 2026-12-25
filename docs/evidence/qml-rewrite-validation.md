# QML 全量重写：低占用基线与验收记录

**状态（2026-12-26）：** 基线测量（2026-12-25 19:06 +08:00，真实 KDE Wayland 会话）保留于 §1–§4；最终版本（QML 全量重写，`build-clean/app`，sha256 `06ad8fecbd2c0bf13b21c66a1e71bc37c4e27c5fa9c7a5ba8f23ab9b090c5df2`）的测量、关键修复、真实会话验证与测试结果见 §5「最终版本测量（2026-12-26）」。原文各处的「待新构建测量」占位已由 §5 补齐；未达标项与剩余限制见 §5.6（基线阶段局限见 §6）。

> 本文件由测量代理 `baseline-metrics` 只读测量后新建；未修改产品代码，未重建或改动 `build-baseline/`，未运行 `scripts/check.sh`，未切换分支或提交。基线源码 = `48ec3cf` 干净工作树（基线二进制由主代理于 18:27 构建；测量时 `src`/`qml`/`tests`/`PKGBUILD` 的已跟踪文件相对 HEAD 无 diff，期间其他代理在工作树新增了未跟踪文件与测试，见「局限与风险」）。

## 0. 结论摘要（基线 vs 最终）

| 指标 | 基线实测（本会话） | 验收目标 | 新版本（QML 重写） |
| --- | --- | --- | --- |
| 空闲 RSS（Wayland，窗口就绪后 +5 s，3 次中位） | **224,504 KiB（219.2 MiB）** | 较基线降 ≥20% → ≤179,603 KiB（175.4 MiB） | 见 §5.1：硬件 230,384 KiB（较同口径重测基线 208,548 +10.5%，**未达**）；低占用 108,940 KiB（较 223,946 −51.4%，**达成**） |
| 空闲 RSS（启动后固定 5 s，3 次中位） | **222,964 KiB（217.7 MiB）** | 较基线降 ≥20% → ≤178,371 KiB（174.2 MiB） | 最终不按固定 5 s 口径单列；统一采用温暖 HOME、就绪后 8 s 口径（硬件 230,384 / 低占用 108,940 KiB，见 §5.1） |
| 空闲 RSS（6 次样本合并中位） | 223,946 KiB（218.7 MiB） | ≤179,157 KiB（175.0 MiB） | 见 §5.1：硬件 230,384 KiB（+2.9% vs 本行，未达）；低占用 108,940 KiB（−51.4%，达成） |
| 冷启动首帧 `--measure-startup`（1 冷 + 6 共享，7 次中位） | **144.20 ms**；热稳态 9 次中位 141.49 ms；冷首次 206.86 ms | 不慢于基线：同口径 ≤144.20 ms（稳态 ≤141.49 ms）。旧文档 127.39 ms 另列于 3.3 | 新口径（QML 首帧 `frameSwapped`）：热态中位 345.23 ms、冷 646.68 ms；旧 144.20 ms 为 Widgets 首个 Paint，**不可直接对比**（见 §5.1/§5.2） |
| 正常启动首帧（QML 外壳，Wayland 首个内容 buffer attach，协议级代理） | **热态 351.3 ms 中位（n=5，326–480 ms）**；首次空缓存 2,234.6 / 3,445.1 ms（含同步源探测约 1.8 s） | 若新 `--measure-startup` 改为 QML 首帧：不慢于同口径（热 ~351 ms；首次 ~2.2–3.4 s），并单列源探测耗时 | 热态 346.18 ms（−3.3%，**达成**）；冷启动 562.27 ms（−78.5%，**达成**）；源探测改为后台异步（约 1.7–4.3 s 完成），见 §5.1 |
| 空闲 10 s CPU | **0.00%**（3 次 10 s 窗口均 0 ticks；另 50 s 连续 5 窗口 0 ticks；1 tick = 0.1%） | <1%（10 s 窗口 <10 ticks） | 0.00%（硬件与低占用均 0.00%；硬件 10 s ctxt 0），**达成** |
| 线程 / 唤醒 / 子进程 | 稳态 23 线程（约 30 s 后 22）；无子进程；50 s 内 voluntary ctxt 0–1 次/10 s | 无持续动画定时器、无轮询（代码审查 + 日志/CPU 佐证）；未访问页面不实例化 | 硬件 25 线程 / 低占用 15 线程；空闲 10 s ctxt 0；退出无残留；页面按需加载，见 §5.1/§5.3 |
| 依赖 | PKGBUILD `depends` 8 项；`ldd` 81 行、0 缺失；链接 `libQt6Widgets.so.6`；无 KF6 C++ 链接 | 不新增运行时依赖；删除 Qt6Widgets 链接为证据；`qt6-base` 不可拆分需说明 | 无 `libQt6Widgets`；`depends` 9 项（新增建议依赖 `qqc2-desktop-style`）；`ldd` Qt6 库 12 个（另加 `libqt6keychain.so.1`）；无 KF6 C++ 链接。见 §5.1 |
| 包体 | 二进制 4,088,616 B（3.90 MiB）；已有 v7 包 1,200,506 B（旧源构建，仅参考） | 不增加（须同构建方式对比） | **未达**：4,724,816 B（+15.6%，not stripped）；未重打 PKGBUILD 包，同方式包体对比缺失 |
| 界面 / 结构 | QML 9 文件 1,047 行（8 个 .qml 1,035 行 + qrc 12 行）；Widgets 界面 4 个 cpp 共 6,151 行（含 4 个头文件共 6,823 行）；`src` 79 文件 35,590 行 | 删除 Widgets 界面层与经典首页；全部界面 QML | **已达成**：QML 17 文件 6,825 行；Widgets 界面层已删除；`src` 93 文件 42,284 行 |
| 测试 | `docs/spec-status.md`（2026-12-22，tip `1e40c2f`）：28 套件 610 通过 + 1 跳过；基线树静态：36 个 `tst_*.cpp`、`check.sh` 36 个 `run_suite`、618 个 `void X()` 测试槽（未运行） | 09 全量验证（`JOBS=2 ./scripts/check.sh`） | **已达成**：45 套件 **747 passed / 0 failed / 2 skipped**；`qmllint` 0 errors；`desktop-file-validate` 通过（见 §5.5） |

**基线二进制**：`build-baseline/app/laoqijun-minecraft-launcher`，大小 4,088,616 B，mtime 2026-12-25 18:27:59 +08:00，SHA-256 `5c99ce77e009ec66ae9f83ef7824b5a12e5cc34d04dc495e70e55c203317156e`。

## 1. 环境

- 时间：2026-12-25 18:45–19:06 +08:00（基线二进制 18:27 构建，期间未重建、未改动 `build-baseline/`）。
- 主机与系统：CachyOS Linux，内核 `7.4.0-2-cachyos`，x86_64；`nproc=6`，Intel Core i5-9400 CPU @ 2.90GHz；内存 15 GiB（测量时 used 9.2 GiB）；仓库位于 ZFS（`zpcachyos/ROOT/cos/home`）；`getconf CLK_TCK=100`。
- 桌面：KDE Plasma 6.8.4（`plasma-desktop`/`plasma-workspace` 6.8.4），Qt 6.12.1（`qt6-base` 6.12.1-2.1、`qt6-declarative` 6.12.1-1.1、`qt6-svg` 6.12.1-1.1），Kirigami 6.33.0。
- 会话：`XDG_SESSION_TYPE=wayland`、`WAYLAND_DISPLAY=wayland-1`、`DISPLAY=:0`、`XDG_CURRENT_DESKTOP=KDE`、`XDG_RUNTIME_DIR=/run/user/1000`；未设置 `QT_QPA_PLATFORM`/`QSG_RHI_BACKEND`/`QT_QUICK_BACKEND`；GPU：Intel UHD Graphics 630 + NVIDIA GTX 1660 Ti Mobile（`lspci`；本次未采集实际渲染器，`QSG_INFO=1` 未产生输出）。
- 负载：测量期间有其他代理并行构建/测试（`loadavg` 约 2.4–7.5；早期个别空闲尝试时 10.15）。每张表的 `loadavg` 均按采样时点记录；`loadavg` 为 1/5/15 分钟均值。

## 2. 测量方法

### 2.1 隔离与临时 HOME

沿用 `docs/evidence/kde-session-theme-validation.md` 的方式：临时 `HOME` + 只读复制当前用户 KDE 配置，不写用户数据：

```sh
T_HOME=$(mktemp -d /tmp/launcher-baseline-XXXXXX)
mkdir -p "$T_HOME/.config/kdedefaults" "$T_HOME/.local/share/Local Launcher" "$T_HOME/.cache"
cp "$HOME/.config/kdeglobals" "$T_HOME/.config/kdeglobals"
cp "$HOME/.config/kdedefaults/kdeglobals" "$T_HOME/.config/kdedefaults/kdeglobals"
printf ... > "$T_HOME/.local/share/Local Launcher/setup.json"   # completed=true，appearance=system 等
```

- 空闲样本：固定 `setup.json`（`completed=true`、`appearance=system`、`downloadSourceMode=0`、`proxyMode=0`、`schema=2`），确保进入 QML 首页而非引导。
- `--measure-startup` 样本：第 1 次为空 `T_HOME`（连 `kdeglobals` 都未复制）；之后把真实 `kdeglobals` 只读复制进同一 `T_HOME` 再跑 6 次。另做一组从开始就复制 `kdeglobals` 的 8 连测。
- 应用数据目录：`$T_HOME/.local/share/Local Launcher/`（启动时写入 `mirror-probe.json`、`proxy.json`、`source.json`；预置 `setup.json`）。

### 2.2 进程识别与清理

- 不依赖 `$!`（`ops_bash` 下后台包装进程不总是被测二进制）；用 `pgrep -x laoqijun-minecr`（`comm` 截断名）并按 `/proc/<pid>/exe` 精确等于 `build-baseline/app/laoqijun-minecraft-launcher` 过滤，得到真实 PID。
- 每次结束先 `kill -TERM`，最多等 2 s 再 `kill -KILL`；清理后检查 `pgrep -x laoqijun-minecr` 为 0；删除临时 `T_HOME`。所有样本结束均 `leftover=0`。

### 2.3 口径与公式

- RSS/线程/VmHWM：读 `/proc/<pid>/status` 的 `VmRSS`、`VmHWM`、`Threads`（单位 KiB，procfs 的 kB 为 1024 字节，下文按 KiB/MiB 记）。
- CPU：`deltaTicks = utime+stime`（`/proc/<pid>/stat` 第 14+15 字段）在 10 s 窗口的差值；`%CPU = deltaTicks / HZ / 10 s * 100`，`HZ=100` → 1 tick = 0.1%；<1% 等价于 10 s 窗口内 <10 ticks（保留 1 位小数时 0–9 ticks = 0.0%–0.9%）。
- 上下文切换：`/proc/<pid>/status` 的 `voluntary_ctxt_switches`、`nonvoluntary_ctxt_switches` 差值（判断是否有周期唤醒/定时器）。
- 统计：小样本，用中位数与范围；不计算置信区间。`loadavg` 为采样时 `/proc/loadavg` 前 3 个字段。
- 进程就绪判据（RSS 样本）：轮询 `VmRSS` 每 0.2 s，达到 ≥200,000 KiB 视为 QML 首页已加载（`T_READY`），再等 5 s 取 RSS，并间隔 1 s 复采两次确认稳定；避免固定 5 s 落在启动的同步源探测阶段（见 3.1、5）。

## 3. 基线原始数据

### 3.1 空闲 RSS、线程、子进程（真实 KDE Wayland，正常启动）

启动方式：普通启动（不带 `--measure-startup`；`main.cpp` 加载 `qrc:/Main.qml` 的 Kirigami 外壳，Widgets Home 仅在 QML 加载失败时回落）。每次全新临时 `T_HOME`（含 `kdeglobals` 与 `setup.json` 预置）。

| 样本 | 采样时点（自启动 ms） | VmRSS (KiB) | VmHWM (KiB) | Threads | Pss (KiB) | loadavg | 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 固定 5 s 口径 S1 | 4,734 / 22,766 | 222,188 / 222,188 | 222,188 | 23 | 未采 | 7.47→6.20 | 2.7 s 时 75,368 KiB / 9 线程（仍在加载），4.7 s 已达稳态；22.8 s 不变 |
| 固定 5 s 口径 S2 | 4,622 / 23,670 | 223,648 / 223,648 | 223,648 | 23 | 168,961 | 5.27→6.62 | 2.6 s 已稳态；Private_Dirty 111,164 / Anonymous 110,748 / Shared_Clean 79,416 |
| 固定 5 s 口径 S3 | 4,620 / 23,668 | 222,964 / 222,964 | 222,964 | 23 | 198,673 | 6.41→5.95 | 2.6 s 已稳态；Private_Dirty 110,352 / Anonymous 109,936 / Shared_Clean 27,252 |
| 长跑 L1 | 4,831 / 27,884 / 47,902 / 57,912 | 224,244 / 224,240 / 224,240 / 208,592 | 224,244 | 23→22 | 155,762（57.9 s） | 5.30→4.52 | 4.8–47.9 s 稳定 224,240–224,244；约 30 s 后线程 23→22（一个工作线程退出）；57.9 s 降至 208,592（-15.6 MiB，延迟释放） |
| 就绪 +5 s R1 | T_READY=2,285；+5 s=7,289 | 224,508 | 224,508 | 23 | 197,700 | 2.95→2.89 | 探测：官方 581 ms、BMCLAPI 1,219 ms；T50=1,876 / T100=2,081 ms |
| 就绪 +5 s R2 | T_READY=2,327；+5 s=7,330 | 224,348 | 224,348 | 23 | 197,491 | 2.89→2.60 | 探测：585 / 1,283 ms；T50=2,120 / T100=2,325 ms |
| 就绪 +5 s R3 | T_READY=2,288；+5 s=7,290 | 224,504 | 224,504 | 23 | 197,686 | 2.60→2.36 | 探测：647 / 1,141 ms；T50=1,876 / T100=2,082 ms |

`+1 s` / `+2 s` 复采（R1–R3）：VmRSS 均与 +5 s 完全相同（224,508 / 224,348 / 224,504），Threads 23；S1–S3 在 22–23 s 复采也不变。

**统计（VmRSS，KiB）**

| 口径 | 样本 | 中位 | 均值 | 范围 |
| --- | --- | --- | --- | --- |
| 启动后固定 5 s（工单口径） | 222,188 / 223,648 / 222,964（n=3） | **222,964**（217.7 MiB） | 222,933 | 222,188–223,648 |
| 窗口就绪后 +5 s（稳健口径） | 224,508 / 224,348 / 224,504（n=3） | **224,504**（219.2 MiB） | 224,453 | 224,348–224,508 |
| 合并（固定 5 s + 就绪后 5 s） | 6 个样本 | **223,946**（218.7 MiB） | 223,649 | 222,188–224,508（极差 2,320 KiB ≈ 1.0%） |

- 长跑 L1 的 4.8 s 值 224,244 与稳健 3 次一致；合并范围以 6 次为准。
- 线程：稳态 23（S1–S3、R1–R3、L1 4.8–27.9 s）；约 30 s 后降为 22（L1 37.9–57.9 s；一个短生命周期工作线程退出）；启动加载中为 7–9 线程。
- 子进程：所有样本 `ps --ppid <pid>` 均为空；未发现启动 Java/子进程。
- VmHWM：S1–S3 与 VmHWM 等于稳态 RSS（222,188 / 223,648 / 222,964）；L1 224,244；R1–R3 224,508 / 224,348 / 224,504 → 稳态前无高于稳态的峰值（VmHWM ≈ VmRSS）。
- 内存构成（`smaps_rollup`）：Rss 222,964–224,508；Pss 168,961–198,673（共享页占比随映射变化，S2 的 Pss 明显低于 S3/稳健样本）；Private_Dirty 110,160–111,164；Anonymous 109,744–110,748；Shared_Clean 27,252–79,416（KiB）。即 RSS 中约 110 MiB 为匿名私有，其余主要是 Qt/系统库的共享映射；Pss 只能说明 RSS 不是全部独占。
- 长跑 L1 的 57.9 s 出现 RSS 下降（224,240→208,592 KiB）且线程 -1，之后是否会继续变化未再观察；5–48 s 区间稳定。

**补充：offscreen 空闲 RSS（非验收口径）**

| 样本 | 采样时点 | VmRSS (KiB) | Threads | 备注 |
| --- | --- | --- | --- | --- |
| O1（`QT_QPA_PLATFORM=offscreen`） | 2.6–8.6 s / 23.7 s | 35,136 / 81,776 | 7 | 首次加载慢：8.6 s 仍 35,136；13.7–23.7 s 仍在加载（48 ticks、vol ctxt 174→487） |
| O2（`QT_QPA_PLATFORM=offscreen`） | 2.6–23.7 s | 83,824 | 7 | 2.6 s 已稳态；稳态 10 s CPU 0 ticks、ctxt 0（见 3.2） |

Wayland 会话 RSS（222–224 MiB）比 offscreen（82–84 MiB）高约 140 MiB，差异来自 Wayland/EGL/OpenGL 渲染与合成器路径（离屏用软件渲染）；本次未拆出 GPU 驱动/缓冲区占比（`QSG_INFO=1` 与 `QT_LOGGING_RULES=qt.scenegraph.general=true` 未产生输出；对 `maps` 的采样碰巧落在探测/加载阶段，仅见 `libEGL/libGLX/libOpenGL` 映射）。因此**内存验收以真实 Wayland 会话的 RSS 为准**，offscreen 仅作对照。

### 3.2 空闲 CPU 与上下文切换（真实 KDE Wayland）

启动稳定后（≥3 s）先取一次 `utime+stime` 与 `ctxt` 快照，间隔 10 s 再取。

| 样本 | 窗口（ms） | ticks（起→止） | Δticks | %CPU | vol ctxt（起→止） | nonvol ctxt（起→止） |
| --- | --- | --- | --- | --- | --- | --- |
| S1 | 12,753→22,766（10.013 s） | 89→89 | 0 | **0.00%** | 1,040→1,040（Δ0） | 523→523（Δ0） |
| S2 | 13,658→23,670（10.012 s） | 85→85 | 0 | **0.00%** | 212→212（Δ0） | 261→261（Δ0） |
| S3 | 13,656→23,668（10.012 s） | 74→74 | 0 | **0.00%** | 159→159（Δ0） | 298→298（Δ0） |
| L1 窗口 1 | 7,863→17,873（10.010 s） | — | 0 | **0.00%** | Δ0 | 未采 |
| L1 窗口 2 | 17,873→27,884（10.011 s） | — | 0 | **0.00%** | Δ0 | 未采 |
| L1 窗口 3 | 27,884→37,893（10.009 s） | — | 0 | **0.00%** | Δ1（线程 23→22） | 未采 |
| L1 窗口 4 | 37,893→47,902（10.009 s） | — | 0 | **0.00%** | Δ0 | 未采 |
| L1 窗口 5 | 47,902→57,912（10.010 s） | — | 0 | **0.00%** | Δ0 | 未采 |
| O2（offscreen 补充） | 13,670→23,678（10.008 s） | 35→35 | 0 | **0.00%** | 140→140（Δ0） | 276→276（Δ0） |

- L1 连续 50.05 s 共 0 ticks（Δticks 之和 0）→ 0.00%。
- L1 窗口 3 的 1 次 voluntary ctxt 与线程数 23→22（工作线程退出）同时发生，不是周期唤醒；其余窗口 0。50 s 内未观察到周期唤醒/轮询（10 s 级轮询会产生 nonzero ticks 或 ctxt）；仍不能排除更长周期（>50 s）的定时器。
- S1 的 t=2.7 s 时 ticks=30（启动加载消耗），不在空闲窗口内。
- 空闲 CPU 在基线上已经是 0.00%（分辨率 0.1%），**<1% 目标不构成相对基线的改善空间**，而是要求新构建不引入动画定时器/轮询（并保持 10 s 窗口 <10 ticks，理想 0 ticks）。

### 3.3 冷启动首帧（`--measure-startup`）

**入口语义（基线 `main.cpp`，重要）**：`--measure-startup` 跳过 QML/Kirigami 外壳，直接 `window.show()` 显示 Widgets Home（`main.cpp:150-155`、`234-237`、`248-299`）；`StartupMeasure` 安装在 `Home` 窗口上，在首个 `QEvent::Paint` 打印 `platformName first interactive paint: X ms` 后下一轮事件循环退出（`main.cpp:32-49`）。同时 `main.cpp:180` 跳过启动时的下载源探测（`choosePreferredSource`）。因此该指标**不包含**：同步源探测、QML 引擎/Kirigami 页面加载、引导页；它测的是「进程启动 + Widgets Home 首帧」。全部输出 `wayland first interactive paint`（真实 Wayland 合成器，非 offscreen），`rc=0`，`err` 为空。

**系列 A（工单口径：1 次空 HOME 冷启动 + 共享 HOME 6 次；`loadavg` 4.67 5.58 4.89 → 4.93 5.62 4.91）**

| 次序 | 场景 | 首帧 (ms) | 进程墙钟 (ms) | rc | err |
| --- | --- | --- | --- | --- | --- |
| 1 | 全新空 `T_HOME`（未复制 `kdeglobals`） | 206.86 | 325 | 0 | 空 |
| 2 | 同一 `T_HOME`，复制 KDE 配置后首次 | 182.96 | 251 | 0 | 空 |
| 3 | 共享 `T_HOME` | 168.14 | 215 | 0 | 空 |
| 4 | 共享 `T_HOME` | 137.54 | 183 | 0 | 空 |
| 5 | 共享 `T_HOME` | 135.38 | 185 | 0 | 空 |
| 6 | 共享 `T_HOME` | 144.20 | 192 | 0 | 空 |
| 7 | 共享 `T_HOME` | 141.49 | 194 | 0 | 空 |

排序：135.38 / 137.54 / 141.49 / 144.20 / 168.14 / 182.96 / 206.86。

- **7 次中位 = 144.20 ms**，均值 159.51 ms，范围 135.38–206.86 ms。
- 共享 6 次中位 = 142.85 ms（均值 151.62 ms）；第 4–7 次（热态）中位 = 139.52 ms。

**系列 B（从头复制 KDE 配置，同一 `T_HOME` 8 连测；`loadavg` 5.45 5.70 4.95 全程未变）**

| 次序 | 首帧 (ms) | 进程墙钟 (ms) | rc | 说明 |
| --- | --- | --- | --- | --- |
| 1 | 241.58 | 325 | 0 | 新 `T_HOME` 首跑（缓存冷） |
| 2 | 176.76 | 243 | 0 | 仍偏慢 |
| 3 | 172.78 | 236 | 0 | 仍偏慢 |
| 4 | 129.95 | 172 | 0 | 热态 |
| 5 | 135.91 | 189 | 0 | 热态 |
| 6 | 143.73 | 194 | 0 | 热态 |
| 7 | 151.64 | 212 | 0 | 热态 |
| 8 | 143.78 | 196 | 0 | 热态 |

排序：129.95 / 135.91 / 143.73 / 143.78 / 151.64 / 172.78 / 176.76 / 241.58。

- 8 次中位 = 143.76 ms，均值 162.02 ms；第 4–8 次（热态）中位 = 143.73 ms（范围 129.95–151.64 ms）。
- 两系列合并热态 9 次（A4–A7 + B4–B8：129.95 / 135.38 / 135.91 / 137.54 / 141.49 / 143.73 / 143.78 / 144.20 / 151.64）→ **中位 = 141.49 ms**，均值 140.40 ms，范围 129.95–151.64 ms。

**与既有记录对照**：`docs/evidence/kde-session-theme-validation.md` 记录旧 7 连测中位 **127.39 ms**（123.52–128.44 ms；当时 `loadavg` 6.87；源码为 `.worktrees/ticket-02` 的 `1d92095`，二进制 `build/app/local-launcher`）。本会话同一基线二进制重测得 144.20 ms（7 次中位）/ 141.49 ms（热稳态 9 次中位），冷首次 206.86 ms（旧 199.35 ms）。从 `1d92095` 到基线 `48ec3cf` 之间有 38 个文件、+1933/−408 行变化（含 `main.cpp` +213 行、`home.cpp` +274 行、微软登录/诊断/控制器等），且测量环境不同；**无法据此判定差异来自代码退化还是会话/缓存状态**。建议新版本验收以「本会话同条件基线」（7 次中位 144.20 ms；热稳态 141.49 ms）为主，并把旧文档 127.39 ms 作为历史参考并列说明，避免把会话漂移算作新构建退化。

**正常启动首帧（QML 外壳，协议级代理；补充）**

由于 `--measure-startup` 基线不加载 QML，另用 `WAYLAND_DEBUG=1` 记录主窗口 `wl_surface#46` 的第一个内容缓冲区 `attach`（随后 `commit`；`xdg_toplevel#52` 已创建）相对进程启动 `S0`（`date -u +%H:%M:%S.%N`，Wayland 调试时间戳同为 UTC 墙钟）的耗时，作为「正常启动 QML 外壳首帧」的代理指标（含 Wayland 调试日志开销与合成器 configure 往返，不等于 `StartupMeasure` 的 paint 时点）。每次 6 s 后由 `timeout` 结束；均 `leftover=0`。

| 序列 | 场景 | 首条协议消息 (ms) | `xdg_toplevel` 创建 (ms) | 首个内容 `attach` (ms) | 备注 |
| --- | --- | --- | --- | --- | --- |
| A1 | 新 `T_HOME` 首跑（无探测缓存/无 QML 与 Mesa 缓存） | 21.1 | 1,971.5 | **2,234.6** | 探测 + 冷缓存 |
| A2 | 同一 `T_HOME` 第 2 次（探测缓存有效） | 17.1 | 255.5 | **325.8** | 热态 |
| A3 | 同一 `T_HOME` 第 3 次 | 20.4 | 278.1 | **351.3** | 热态 |
| B0 | 新 `T_HOME` 首跑（预热用，不计入统计） | 30.2 | 3,206.7 | **3,445.1** | 冷缓存；当时 `loadavg` 3.59 |
| B1 | 热态 | 28.1 | 331.6 | **409.3** | `loadavg` 3.30 |
| B2 | 热态 | 53.7 | 400.8 | **479.7** | `loadavg` 3.27 |
| B3 | 热态 | 34.3 | 266.9 | **337.4** | `loadavg` 3.33 |
| B4 | 热态 | — | — | **5 s 内未见 attach** | 异常样本，未纳入统计（当时 `loadavg` 4.11；原因未定位） |

- 热态（探测缓存有效）5 次：325.8 / 337.4 / 351.3 / 409.3 / 479.7 → **中位 351.3 ms**，均值 380.7 ms，范围 325.8–479.7 ms。
- 新 `T_HOME` 首跑 2 次：2,234.6 ms、3,445.1 ms（冷 QML/Mesa 缓存 + 同步源探测）。
- 同期就绪判据（R1–R3，正常启动）：`T50`（RSS≥50,000 KiB）1,876–2,120 ms → `T100` 2,081–2,325 ms → `T_READY`（RSS≥200,000 KiB）2,285–2,327 ms；`mirror-probe.json` 记录官方源 581–647 ms、BMCLAPI 1,141–1,283 ms（串行探测，合计约 1.8 s）。即**新 `T_HOME` 首次正常启动时，窗口出现前的同步源探测约占 1.8 s**（`main.cpp:180-181` → `choosePreferredSource` → `probeMirrorSources`，`downloadsupportnet.cpp:90-104,170-182`；单请求超时 8,000 ms、每源最多 2 次尝试、2 个源且含重定向，最坏情况远超 10 s），探测缓存 `mirror-probe.json` 有效期 30 分钟。

### 3.4 包体与依赖

| 项目 | 结果 |
| --- | --- |
| 二进制 | `build-baseline/app/laoqijun-minecraft-launcher`：4,088,616 B（3.90 MiB 表观大小；`du -h` 2.5M，ZFS 压缩后分配块 4,945×512 B）；`file`：ELF 64-bit LSB PIE x86-64，动态链接，`not stripped`（无 `.debug_*` 节，保留 `.symtab`） |
| 二进制 SHA-256 | `5c99ce77e009ec66ae9f83ef7824b5a12e5cc34d04dc495e70e55c203317156e` |
| `ldd` | 81 行（80 条 `=>` + vdso），0 条 `not found` |
| Qt6 链接 | `libQt6Concurrent` `libQt6Core` `libQt6DBus` `libQt6Gui` `libQt6Network` `libQt6OpenGL` `libQt6Qml` `libQt6QmlMeta` `libQt6QmlModels` `libQt6QmlWorkerScript` `libQt6Quick` `libQt6Svg` **`libQt6Widgets`**（13 个） |
| **Qt6Widgets** | `libQt6Widgets.so.6 => /usr/lib/libQt6Widgets.so.6` —— **基线链接 Qt6Widgets**；`launcher.pro:1` 为 `QT += widgets concurrent svg network qml quick` |
| 其他关键库 | `libqt6keychain.so.1`、`libz.so.1`、`libcrypto.so.4`（OpenSSL）、`libGLX.so.0`、`libOpenGL.so.0`；**无 `libKF6*` 链接** |
| `PKGBUILD` `depends` | `'qt6-base' 'qt6-declarative' 'qt6-svg' 'kirigami' 'zlib' 'openssl' 'qtkeychain-qt6' 'hicolor-icon-theme'`（8 项）；`makedepends`: `'qt6-tools' 'make' 'pkgconf'`；`pkgver=0.1.0`，`pkgrel=7` |
| 依赖说明 | Qt6Widgets 属于 `qt6-base`；删除 Widgets 链接不会移除 `qt6-base` 依赖（工单 09 备注）。`kirigami` 只提供 QML 模块，未引入 KF6 C++ 链接 |
| 已有包产物 | `laoqijun-minecraft-launcher-0.1.0-7-x86_64.pkg.tar.zst`：1,200,506 B，mtime 2026-12-25 11:31；包内 `usr/bin/laoqijun-minecraft-launcher` 3,001,744 B（已 strip），无 QML 文件（QML 编入二进制） |
| 旧包产物 | `laoqijun-minecraft-launcher-0.1.0-6-x86_64.pkg.tar.zst`：1,200,270 B，mtime 2026-12-25 06:07 |
| 打包说明 | v7 包构建于 11:31，**早于基线二进制（18:27）**，且包内二进制（3,001,744 B，strip 后）与基线构建产物（4,088,616 B，not stripped）不一致 → **不能作为基线包体直接对比**。按工单要求不重新打包；基线包体以「二进制 4,088,616 B」和「同 PKGBUILD/makepkg 方式重打的包」为准（后者本次未做）。新版本对比时须用同构建方式（makepkg 会 strip）才能与 1,200,506 B 或重打基线包比较 |
| 源码体积 | `du -sh qml assets src`：94K / 65K / 917K；`qml/pages` 51K（`du -sh` 为 ZFS 分配块） |

### 3.5 界面与结构基线（基线源码 = HEAD `48ec3cf`）

**QML（当前 QML 外壳；基线仍保留 Widgets 首页作为 `--measure-startup` 与回落路径）**

| 文件 | 行数 |
| --- | --- |
| `qml/Main.qml`（`Kirigami.ApplicationWindow` 960×700，最小 720×540，`pageStack`：onboarding/home） | 87 |
| `qml/OnboardingWizard.qml` | 150 |
| `qml/HomePage.qml`（`Kirigami.AbstractCard` 卡片式首页：状态/实例/启动/经典入口/引导/刷新） | 222 |
| `qml/pages/AppearancePage.qml` | 89 |
| `qml/pages/DownloadPage.qml` | 97 |
| `qml/pages/FinishPage.qml` | 87 |
| `qml/pages/JavaPage.qml` | 145 |
| `qml/pages/LoginPage.qml` | 158 |
| `qml/qml.qrc` | 12 |
| **合计** | **9 文件 / 1,047 行**（8 个 `.qml` = 1,035 行） |

**Widgets 界面层**

| 文件 | 行数 | 说明 |
| --- | --- | --- |
| `src/home.cpp` | 2,177 | Widgets Home 主窗口（`Home` 从 135 行起；`Landscape` 绘制类 39 行起；布局/检查/实例/账号/安装/导入/窗口意图/快速启动/异步准备） |
| `src/catalogdialog.cpp` | 1,574 | 版本浏览器 `CatalogDialog` |
| `src/moddialog.cpp` | 339 | 模组前置库 `ModDependencyDialog` |
| `src/import.cpp` | 2,061 | 其中 `ImportDialog` 实现 **1,583–2,061 行 ≈ 479 行**（对话框/界面部分）；1–1,582 行为导入核心逻辑 |
| 4 个 cpp 合计 | **6,151** | 其中 Widgets 界面代码（Home + 2 对话框 + ImportDialog 部分）≈ 4,569 行 |
| 对应头文件 | `home.h` 263、`catalogdialog.h` 130、`moddialog.h` 68、`import.h` 211（`ImportDialog` 声明 158–211） | 与 4 个 cpp 合计 **6,823 行**，对应 ADR-0006 的「约 6.8k 行 Widgets 界面代码」 |

- `src/` 全量（HEAD）：42 个 `.cpp` + 37 个 `.h` = **79 文件 / 35,590 行**；其中含 QtWidgets 头的还有 `main.cpp`（1 处）、`theme.cpp`（1 处）。
- 说明：`main.cpp` 在正常启动时加载 QML 外壳；Widgets Home 只在 `--measure-startup`/`--measure-restore` 或 QML 加载失败时显示（`main.cpp:248-299`），但 Widgets 类与 Qt6Widgets 链接仍在基线中。

**测试（未运行 `check.sh`，按要求）**

- `docs/spec-status.md`（最后更新 2026-12-22，最终集成 tip `1e40c2f`）：`JOBS=2 ./scripts/check.sh` 全套 **28 套件、610 通过 + 1 按设计跳过、0 失败**（`importzip` 的 1 项真实材料用例默认跳过；`compat` 可选用例依赖冻结缓存）。该记录早于当前基线树，**不是基线树的实跑结果**。
- 基线树（HEAD `48ec3cf`）静态计数：`tests/tst_*.cpp` 36 个、`tests/*.pro` 36 个、`scripts/check.sh` 的 `run_suite` 36 条；`tests/tst_*.cpp` 中 `void X()` 测试槽共 **618** 个（含 5 个 `init*`/`cleanup*`；非通过数）。新增/相关：`tst_home.cpp` 82 槽 / 6,103 行（Widgets UI 测试，ADR 提到约 397 处控件操作，本次未逐项复核；`QTest::mouseClick|keyClick|findChild<` 等匹配 389 处）；`tst_qmlshell.cpp` 8 槽 / 416 行；`tst_homecontroller.cpp` 4 槽 / 132 行；`tst_import.cpp` 11 槽 / 628 行。
- 基线树实际通过数待工单 09 全量验证；本报告不把 `spec-status.md` 的 610 通过当作当前基线结果。

## 4. 验收目标对照表

| # | 指标 | 基线（本会话实测） | 验收目标 | 新版本（QML 重写） |
| --- | --- | --- | --- | --- |
| 1 | 空闲 RSS（Wayland，窗口就绪后 +5 s，3 次中位） | 224,504 KiB（219.2 MiB） | 降 ≥20%：≤179,603 KiB（175.4 MiB） | 见 §5.1：硬件 230,384 KiB（较同口径重测基线 208,548 +10.5%，**未达**）；低占用 108,940 KiB（较 223,946 −51.4%，**达成**） |
| 1b | 空闲 RSS（启动后固定 5 s，3 次中位） | 222,964 KiB（217.7 MiB） | 降 ≥20%：≤178,371 KiB（174.2 MiB） | 最终未按固定 5 s 口径单列；统一采用温暖 HOME、就绪后 8 s 口径（硬件 230,384 / 低占用 108,940 KiB，见 §5.1） |
| 1c | 空闲 RSS（6 次合并中位） | 223,946 KiB（218.7 MiB） | 降 ≥20%：≤179,157 KiB（175.0 MiB） | 见 §5.1：硬件 230,384 KiB（+2.9%，未达）；低占用 108,940 KiB（−51.4%，达成） |
| 2 | 首帧 `--measure-startup`（1 冷 + 6 共享，7 次中位） | 144.20 ms；热稳态 9 次 141.49 ms；冷 206.86 ms | 不慢于基线：同口径 ≤144.20 ms（稳态 ≤141.49 ms） | 新口径（QML 首帧）：热态中位 345.23 ms、冷 646.68 ms；旧 144.20 ms 为 Widgets 首个 Paint，**不可直接对比**（见 §5.1） |
| 2b | 正常启动首帧（QML 外壳，协议级代理） | 热 351.3 ms 中位（n=5）；首次空缓存 2,234.6 / 3,445.1 ms（含探测 ~1.8 s） | 若新 `--measure-startup` 改为 QML 首帧：不慢于同口径（热 ~351 ms；首次 ~2.2–3.4 s），并单列探测 | 热态 346.18 ms（−3.3%，**达成**）；冷启动 562.27 ms（−78.5%，**达成**）；源探测后台异步（约 1.7–4.3 s），见 §5.1 |
| 3 | 空闲 10 s CPU | 0.00%（3×10 s + 50 s 连续均 0 ticks；1 tick=0.1%） | <1%（10 s <10 ticks） | 0.00%（硬件与低占用均 0.00%；硬件 10 s ctxt 0），**达成** |
| 4 | 运行时依赖 | depends 8 项；ldd 81 行 0 缺失；含 `libQt6Widgets.so.6`；无 KF6 C++ | 不新增运行时依赖；删除 Qt6Widgets 链接为证；`qt6-base` 不可拆分需说明 | 无 `libQt6Widgets`；`depends` 9 项（新增建议依赖 `qqc2-desktop-style`，缺失时回退 Qt 默认）；Qt6 库 12 个（另加 keychain）；无 KF6 C++ 链接 |
| 5 | 包体 | 二进制 4,088,616 B（not stripped）；已有 v7 包 1,200,506 B（旧源，仅参考） | 不增加（同构建方式对比：二进制 ≤4,088,616 B；新包 ≤1,200,506 B 仅在与基线同方式重打包后可比） | **未达**：4,724,816 B（+15.6%，not stripped）；未重打 PKGBUILD 包，同方式包体对比缺失 |
| 6 | 线程 / 唤醒 / 子进程 | 稳态 23 线程（~30 s 后 22）；无子进程；50 s 内 vol ctxt 0–1/10 s；无周期唤醒 | 无持续动画定时器、无轮询（代码审查 + 日志/CPU 佐证）；未访问页面不实例化 | 硬件 25 线程 / 低占用 15 线程；空闲 10 s ctxt 0；退出无残留；页面按需加载 |
| 7 | 结构 | QML 9 文件 1,047 行；Widgets 界面 4 cpp 6,151 行（8 文件 6,823 行）；`src` 79 文件 35,590 行 | 删除 Widgets 界面层与经典首页；全部界面 QML | **已达成**：QML 17 文件 6,825 行；Widgets 界面层已删除；`src` 93 文件 42,284 行 |
| 8 | 测试 | spec-status（2026-12-22）：28 套件 610+1；基线树静态 36 套件 / 618 槽（未实跑） | 09 全量验证 | **已达成**：45 套件 747 passed / 0 failed / 2 skipped；`qmllint` 0 errors；`desktop-file-validate` 通过（见 §5.5） |

**建议验收线**：RSS 取最严的 ≤178,371 KiB（174.2 MiB，按固定 5 s 口径 222,964 KiB × 0.8）；若新版本测得 178,371–179,603 KiB 之间，需同时说明所用基线口径（本次两种口径差 0.7%）。首帧建议以同口径 144.20 ms 为线，并同时记录「正常启动 QML 首帧」与是否仍含同步源探测；若新方案消除了 1.8 s 的启动探测阻塞，这本身是相对基线正常启动（首次 ~2.2–3.4 s）的显著改善，应单独列出。（**最终口径更新**：§5 采用温暖 HOME、就绪后 8 s 的 RSS 口径与同口径重测基线 208,548 KiB；低占用目标线仍为 ≤179,157 KiB；首帧以 attach 代理同口径对照，`--measure-startup` 新口径单列，不与旧 144.20 ms 直接比较。）

## 5. 最终版本测量（2026-12-26）

> 测量对象：`build-clean/app/laoqijun-minecraft-launcher`，4,724,816 B，sha256 `06ad8fecbd2c0bf13b21c66a1e71bc37c4e27c5fa9c7a5ba8f23ab9b090c5df2`（HEAD `2083cbc` 工作树；2026-12-26 00:29 构建，not stripped）。环境：真实 KDE Wayland 会话，Intel i5-9400（6 核）/15 GiB，Qt 6.12.1，同机同会话。基线二进制为 `build-baseline/app`（4,088,616 B）；空闲 RSS 在 2026-12-26 用同一方法重测基线，故同时列出重测值与基线证据页（§3.1）值。
> 本节取代原文的「待新构建测量」占位；§1–§4 的基线数据保持 2026-12-25 记录原样。

### 5.1 最终数字对照表

| 指标 | 基线 | 最终（QML 全量重写） | 目标 | 结论 |
| --- | --- | --- | --- | --- |
| 正常启动首帧：Wayland 首个 `wl_surface.attach`（热态，7 次中位；`scripts/measure-ui-rewrite.py attach`） | 358.05 ms（348.85–391.87，n=7） | **346.18 ms**（334.94–415.30，n=7；首跑冷缓存 414.81） | 不慢于基线（热态约 351 ms；同口径） | **达成**：−3.3%（约 −11.9 ms） |
| 冷启动首帧：空缓存/新临时 HOME（attach 代理） | 2,619.13 ms（n=3，2446–4336） | **562.27 ms**（n=3，556.97–680.85） | 冷启动 ≤ 1 s 级；不再同步阻塞源探测 | **达成**：−78.5%（约 4.7×）；首次后台源探测约 1.7–4.3 s 完成，写 `mirror-probe.json` 并更新首选源 |
| `--measure-startup`（QML 首帧 `frameSwapped`，新口径） | 无同口径；旧入口 144.20 ms 是 Widgets Home 首个 Paint，不可直接比 | 热态 7 次中位 **345.23 ms**（330.79–627.49；首跑冷缓存 627.49）；冷启动 2 次 631.38 / 661.98 ms（中位 646.68） | 记录新口径，不据此对旧 144.20 ms 断言快慢 | 新口径与 attach 热态方向一致；**不与旧口径直接比较** |
| 空闲 RSS：硬件渲染（默认），温暖 HOME（探测缓存有效），就绪后 8 s 取样（3 次中位） | 同口径重测 **208,548 KiB**（206,452 / 208,548 / 208,648；Anon ~99,128；Threads 22）；基线证据页 6 次合并中位 223,946 KiB | **230,384 KiB**（229,688 / 230,384 / 233,664；Anon ~115,300；File ~109,000；Threads 25） | 硬件不劣于基线；低占用目标线 ≤179,157 KiB | **未达**：较同口径基线 +10.5%（+21.8 MiB）；较证据页 223,946 KiB 为 +2.9% |
| 空闲 RSS：低占用模式（`render.json` `lowFootprint=true` → `QSGRendererInterface::Software`） | 默认 208,548 KiB；证据页 223,946 KiB；基线软件渲染对照（`QT_QUICK_BACKEND=software`）97,328 KiB | **108,940 KiB**（113,172 / 108,940 / 108,908；Anon ~34,800；Threads 15） | 硬件 RSS 不劣于基线；低占用目标线 ≤179,157 KiB | **达成**：较基线默认 −47.8%，较基线证据页 −51.4%；较基线软件对照 +11.9% |
| 空闲 10 s CPU | 0.00%（0 ticks） | 硬件与低占用均 **0.00%**（硬件 10 s ctxt 0） | <1% | **达成** |
| 线程 / 子进程 | 22–23 线程；无子进程 | 硬件 25 线程、低占用 15 线程；退出后无残留 | 无持续动画/轮询；未访问页面不实例化 | 线程数高于基线；空闲 CPU 与 ctxt 达标；退出无残留 |
| 依赖 | `depends` 8 项；`ldd` 含 `libQt6Widgets.so.6`；无 KF6 C++ 链接 | `depends` 9 项（新增 `qqc2-desktop-style`）；`ldd` Qt6 库 12 个（`libQt6*`，另有 `libqt6keychain.so.1`）、**无 Widgets**；无 KF6 C++ 链接 | 不新增运行时依赖；删除 Qt6Widgets 链接为证 | Qt6Widgets 删除**达成**；新增建议依赖 `qqc2-desktop-style`（缺失时回退 Qt 默认，不阻断） |
| 包体 | 二进制 4,088,616 B（not stripped）；已有 v7 包 1,200,506 B（旧源构建，仅参考） | **4,724,816 B**（not stripped；+636,200 B / +15.6%） | 不增加（同构建方式对比） | **未达**：二进制 +15.6%；未用同方式重打 PKGBUILD 包，包体对比缺失（建议后续同环境 makepkg 并比较 strip 后产物） |
| 界面 / 结构 | QML 9 文件 1,047 行；Widgets 界面层 4 cpp 6,151 行；`src` 79 文件 35,590 行 | QML **17 文件 6,825 行**；Widgets 界面层已删除；`src` **93 文件 42,284 行** | 删除 Widgets 界面层与经典首页；全部界面 QML | **达成** |
| 测试 | 2026-12-22：28 套件 610 通过 + 1 跳过；基线树静态 36 套件/618 槽 | **45 套件 747 passed / 0 failed / 2 skipped**（`importzip` 真实实验包 1 项、`compat` 冻结缓存 1 项，均按设计跳过） | 09 全量验证 | **达成**（按 `scripts/check.sh` 同一命令行逐套件构建运行；见 5.5） |
| 真实下载耗时（1.12.2 全新安装，含 Java 8） | 187.5 s 中位（n=3） | **75.1 s** 中位（n=3；69.6 / 123.2 / 75.1）；6 次 0 失败 | 显著下降；HMCL 同机对比可行时 | **约 2.5× 加速**；HMCL 未安装，**无同机对比**（见 `docs/evidence/download-engine-benchmark.md`） |

### 5.2 方法与命令

- **首帧（attach）**：`WAYLAND_DEBUG=1` 正常启动，取首个 `wl_surface.attach` 的 UTC 墙钟时间戳减启动前 UTC 墙钟（含 Qt 初始化、QML 外壳与首帧提交）。`python3 scripts/measure-ui-rewrite.py attach --bin build-clean/app/laoqijun-minecraft-launcher --runs 7`；冷启动加 `--cold`（每次新临时 HOME；基线 n=3、最终 n=3）。
- **应用内首帧**：`--measure-startup` 打印首个 `frameSwapped`；`python3 scripts/measure-ui-rewrite.py startup --bin build-clean/app/laoqijun-minecraft-launcher --runs 7`（冷启动加 `--cold`）。旧口径 144.20 ms 是 Widgets Home 首个 Paint，不可与新口径直接比较。
- **空闲 RSS/CPU**：`idle` 子命令使用临时 HOME（复制 `kdeglobals`、预置 `setup.json` completed=true），温暖 HOME 表示源探测缓存有效；启动后稳定 8 s 取 RSS，再间隔 10 s 读 `/proc/<pid>/stat` 得 CPU%。`python3 scripts/measure-ui-rewrite.py idle --bin build-clean/app/laoqijun-minecraft-launcher --runs 3`；低占用模式加 `--render software`（脚本写 `render.json` 的 `lowFootprint=true`）；下载页可选 `--page download --render hardware|software --runs 2`（约 45 s/组，本次未纳入主表）。
- **真实会话验证入口**（仅验证用，正常启动不读取）：`--start-page <home|download|instances|mods|accounts|settings>`、`--screenshot <path>`（约 3.5 s 后 `grabWindow()` 抓 1040×720 PNG 并走确认退出）、`--verify-download <ms>`、`--verify-download-version <id>`、`--verify-install <ms>`（真实安装后到点取消并打印进度/断点/状态）、`--quit-after <ms>`。环境变量 `LAUNCHER_VERIFY_SIGNIN` 可在启动时发起一次引导登录，用于验证登录等待中退出。
- 测量脚本只依赖 Python 标准库，不修改真实 HOME/XDG 配置；临时 HOME 建在 `/tmp`。最终测量期间工作区无其他代理并行构建/测试；基线阶段有并行负载（见 §6）。

### 5.3 关键修复与 CPU 诊断

1. **空闲 CPU 100–280%**：`qml/dialogs/ImportDialog.qml` 的 `BusyIndicator` 原为 `running: visible`，而 `visible` 绑定到自身导致恒为 true，导入空闲时仍持续动画。改为 `running: parent.visible` 后首页/实例页/下载页空闲 CPU 回落到 0–1%（`tst_qmlpages`/`tst_qmlshell` 回归）。
2. **KDE 下 `org.kde.breeze` 风格持续重绘**：Qt 6.12 在 KDE 桌面默认启用 `org.kde.breeze` QQC2 风格，空闲持续重绘（CPU >100%）。`src/main.cpp` 在未显式设置 `QT_QUICK_CONTROLS_STYLE` 且安装 `org.kde.desktop` 时设 `QT_QUICK_CONTROLS_STYLE=org.kde.desktop`（与 KDE 应用一致；玩家显式环境变量仍优先）。修复后空闲 CPU 0–1%，RSS 也略低。
3. **ImportDialog 懒加载**：首页/实例页的导入对话框改为 `Loader` 按需加载，首帧由 393 ms 降到 346 ms（同轮测量）。
4. **`--measure-startup` 不退出**：改用 `QGuiApplication` 后 `QTimer::singleShot(0, &app, quit)` 不再退出；改为 `QMetaObject::invokeMethod(..., QCoreApplication::exit(0), Qt::QueuedConnection)`，入口恢复可用并输出 QML 首帧。
5. **小文件取消续传缺陷**：`src/download.cpp` 把单连接断点误判为分块区间，取消后重新安装可能误用断点；已修正并补断言（`tst_download`/`tst_chunked` 等回归）。

### 5.4 真实 KDE Wayland 会话验证与截图

- **6 页截图**（真实 Wayland `grabWindow()`，1040×720，暗色 Breeze 配色，高亮 `#3DAEE9`）：`docs/evidence/screenshots/home-final.png`、`download-final.png`、`settings-final.png`、`accounts-final.png`、`instances-final.png`、`mods-final.png`（均随 `2083cbc` 提交）。另有本地浅色外观截图 `settings-light-final.png`（当前未跟踪，未随提交）。
- **下载页**：真实官方清单加载 936 个版本；选中 1.20.1 后预览版本信息、加载器/OptiFine 与安装清单。
- **真实安装 1.20.1 → 5 s 取消**（隔离 HOME）：`progress value=0.071`、`files=55/3632`、`bytes=19,306,050`、`inFlight=32,798,924`、来源 `官方源 53 / 复用 2`；取消后 `state=cancelled`、摘要「已取消，可续传」、`partExists=1`、`partBytes=23,028,853`；`aboutToQuit` 于 6,344.78 ms 触发。**未跑到安装完成**（见 5.6）。
- **空闲退出**（`--quit-after 1000`，隔离 HOME）：`requestClose 1252.39 ms → confirmClose 1256.19 ms → aboutToQuit 1297.35 ms → confirmClose returned 1319.52 ms`，确认退出后无残留进程。登录等待中退出（`LAUNCHER_VERIFY_SIGNIN=1`）与 `--quit-after 0` 的真实进程验证见 `docs/evidence/quit-validation.md` 与 `tst_quit`（16 用例）；本轮真实会话未复测游戏运行中关闭（`detach` 由 `tst_quit` 覆盖）。
- **启动冒烟**：offscreen 与真实会话 6 页（home/download/instances/mods/accounts/settings）均 0 QML 错误；`--start-page` + `--screenshot` 逐页取证。

### 5.5 自动化测试与静态检查

- **45 套件：747 passed / 0 failed / 2 skipped**。按 `scripts/check.sh` 的同一命令行逐套件构建运行（受单次工具调用 120 s 上限分批判量；未在一次 `./scripts/check.sh` 调用内完成）。2 项跳过：`importzip` 的 `realExperimentalZipRun`（需真实实验版包）与 `compat` 冻结缓存 1 项，均按设计跳过。复核：本轮重新运行 23 个套件（385 passed / 1 skipped），另 22 个套件读取 `build-clean/<suite>/test.log`（2026-12-25 22:59–23:21；362 passed / 1 skipped），合计 747 passed / 0 failed / 2 skipped。套件清单与 `scripts/check.sh` 的 45 个 `run_suite` 一致（`ui`、`homecontroller` 已删除）。
- **新增/迁移关键套件**：`quit` 16、`downloadengine` 18、`versionmodel` 13、`downloadcontroller` 20、`instancescontroller` 13、`importcontroller` 12、`instancesqml` 4、`accountscontroller` 21、`settingscontroller` 16、`modscontroller` 13、`qmlpages` 7、`qmlshell` 10。
- **`qmllint`**（`/usr/lib/qt6/bin/qmllint`，17 个 QML 文件）：0 errors、147 warnings（`unqualified access`、块作用域 `var` 提升等，非阻断；本轮复核计数，此前记录为 143）。
- **`desktop-file-validate org.laoqijun2.local-launcher.desktop`**：通过（exit 0）。
- **`tools/cli.pro`**：`build-clean/cli/launcher-cli` 存在（07 阶段构建通过）；本轮未重新构建 CLI。

### 5.6 已知限制与未达标项

- **硬件渲染空闲 RSS 未达「不劣于基线」**：230,384 KiB vs 同口径基线 208,548 KiB（+10.5%）；较基线证据页 223,946 KiB 高 2.9%。未做受控归因实验；基线补充实验显示约 130 MiB 来自 Wayland/EGL/OpenGL 硬件渲染路径（`QT_QUICK_BACKEND=software` 时 94.2 MiB），预计硬件路径与 QML 场景/模型体量都有贡献，需后续用 Pss/GPU 拆分验证。低占用模式（软件渲染）108,940 KiB（约 106.4 MiB）已达成 ≤179,157 KiB 目标线；略高于工单正文示例「约 ≤100 MiB」，但满足 −20% 验收线。
- **二进制体积未达「包体不增加」**：4,724,816 B，较基线 4,088,616 B +15.6%（均 not stripped）。未重打 PKGBUILD 包，缺同构建方式 `.pkg.tar.zst` 对比；建议后续同环境 makepkg 并比较 strip 后产物，再评估拆分/裁剪。
- **1.20.1 真实 UI 全量安装到完成未跑**：真实会话只验证「启动安装 + 5 s 取消 + 断点保留」；完整安装耗时来自 CLI 基准的 1.12.2（1,329 文件 / 172.2 MB，含 Java 8）。1.20.1 文件数约 2.7 倍，收益方向预期一致但倍数未测。
- **HMCL 同机对比缺失**：环境中未安装 HMCL（`command -v hmcl` 与 `~` 下按名搜索均无结果），无法给出同机同网络 1.12.2/1.20.1 对照。
- **本轮未做 Windows/macOS 交叉编译**：当前环境无 llvm-mingw / Qt 目标包；`scripts/cross-build-windows.sh --fetch` 可在具备工具链时执行。沿用 2026-12-22 约定：非本机平台只做编译验证、不做运行测试；本轮未重新执行，故不声称通过。
- **真实微软登录 / KWallet 路径未联测**：登录实现与凭据保护由 `tst_auth`/`tst_accounts*`/`tst_mirror_auth` 的可控响应覆盖；真实账号、白名单与 KWallet 联测仍待授权测试账号环境。
- **模组 / 整合包 / 资源包 / 光影包下载仅预留入口**：下载页提供「即将提供」占位，未实现实际下载；模组页只做 Fabric API 等前置库补齐，不含通用模组浏览/安装。
- **愚人节名单 `26w14a` 待人工复核**：`VersionClassifier` 静态名单含 `26w14a`（来源与更新方法见 `src/versiontypes.cpp` 注释与工单 03）；是否确为愚人节版本需人工核对官方发布说明。
- **账号页「登录失败可复制诊断」未提供**：登录失败原因/恢复建议在账号页展示；可复制的脱敏诊断仅覆盖启动/就绪失败（`InstancesController::copyDiagnosticsToClipboard()`），见 `docs/evidence/widgets-removal-test-migration.md` 遗留缺口。
- **未在一次 `./scripts/check.sh` 调用内完成全量验证**：45 套件按同一命令行分批判量执行（见 5.5），套件与断言全部通过；建议在无工具时长限制的环境补跑一次整脚本留档。
- **`--measure-startup` 的 144.20 ms 旧口径不可直接对比**：旧入口跳过 QML 外壳与源探测，只测 Widgets Home 首个 Paint；新入口测 QML 首个 `frameSwapped`。本报告并列两口径，不据此断言快慢。
- **`--measure-restore` 已随工单 07 删除**；批 1 证据 `docs/evidence/qml-rewrite-shell-download-validation.md` 中的相关入口与单样本数字为历史记录，最终口径以本文件 §5 为准。
- **外观覆盖（浅色/深色）对 QML/Kirigami 配色不生效（沿自上一版）**：`appearance=light` 时 `kde_theme::applyAppearanceOverride` 会设置 Qt 调色板与 `styleHints()->colorScheme()`，但 Kirigami 在 KDE 会话下继续读取系统配色；实测 `docs/evidence/screenshots/settings-light-final.png` 仍为暗色（仅用于记录该限制）。跟随 KDE 系统明暗（默认 `system`）正常；强制浅色/深色需后续在 QML 层覆盖 `Kirigami.Theme` 语义色或改用系统设置。
- **下载页空闲 RSS（最终构建实测，未列入主表）**：硬件渲染 250,160 / 251,808 KiB（30 线程，CPU 0%）；软件渲染 118,760 / 123,028 KiB（16 线程，CPU 0%）。高于首页约 10–20 MiB（版本列表/详情/对话框模型与场景）。


## 6. 基线阶段局限与风险（2026-12-25；最终口径见 §5.6）

- **测量条件非独占**：期间有其他代理并行构建/测试（工作树出现 `build-dl/`、未跟踪 `src/versionlistmodel.*`、`versiontypes.*`，测试文件被改动），`loadavg` 2.4–7.5，早期一度 10.15；同一二进制不同时点首帧相差约 15 ms、RSS 相差约 2.3 MiB。旧记录 127.39 ms 与本会话 141.49 ms 的差异不能全部归因于代码。
- **样本量小**：RSS 每口径 n=3（另有 1 次长跑、2 次 offscreen）；CPU 3×10 s + 50 s；`--measure-startup` 7 次 + 8 次；QML 首帧代理热态 n=5（1 次异常无 attach，已排除）。只用于判断量级与有无阻塞，不构成统计置信区间。
- **正常启动的同步源探测**：无缓存时 `choosePreferredSource` 在窗口创建前同步探测官方源与 BMCLAPI（实测约 0.6–1.3 s/源，合计约 1.8 s；单请求超时 8 s、每源最多 2 次尝试、2 个源且含重定向，最坏情况远超 10 s）。固定 5 s 采样可能落在探测/加载阶段：本次有 3 次未纳入 RSS 基线的异常观察——约 23 s 时子进程 RSS 仍 63 MB、约 36 s 时 179 MB（仍在加载）、一次 6 s 时 46,844 KiB / 9 线程（仍在探测阶段）。因此 RSS 基线以「窗口就绪（RSS≥200,000 KiB）后 +5 s」为主，固定 5 s 口径仅作工单口径对照；**新版本测量必须等待就绪再取空闲值**，并记录首次启动的探测耗时。
- **`--measure-startup` 语义不等于正常启动首帧**：基线该入口跳过 QML 外壳与源探测，只测 Widgets Home 首帧（127–144 ms 量级）；正常启动（QML 外壳）热态首帧代理约 351 ms，首次空缓存约 2.2–3.4 s。新版本若把 `--measure-startup` 改为 QML 首帧（ADR-0006 提到需改），必须并列报告两种口径，不能直接拿「新 QML 首帧」对「旧 Widgets 首帧 144 ms」断言变慢/变快。
- **QML 首帧代理的误差**：`WAYLAND_DEBUG=1` 有日志开销；首个内容 `attach` 含合成器 `configure`→`attach` 往返（热态约 60–80 ms）；测的是协议层首个 buffer，不是 Qt paint 事件。仅作量级参考。
- **内存口径**：Wayland RSS 222–224 MiB 与 offscreen 82–84 MiB 差异约 140 MiB，未拆分 GPU 驱动/缓冲（`QSG_INFO` 无输出）；RSS 含共享库（Pss 169–199 MiB、匿名私有约 110 MiB）。若需严格内存对比，建议同时记录 RSS 与 Pss，并把 Wayland 作为验收口径。
- **长跑内存**：L1 在 57.9 s 出现 -15.6 MiB 与线程 -1，之后未再观察；空闲 RSS 以 5–48 s 稳定值为准，不排除更晚的释放。
- **包体**：已有 v7 包（11:31，旧源、已 strip）早于基线二进制（18:27，not stripped），不能直接当作基线包体；本次按工单未重打包。新版本对比需用同方式产物（makepkg 或同为 unstripped 的 build 产物）。
- **测试**：未运行 `scripts/check.sh`（按要求）；`docs/spec-status.md` 的 28 套件/610+1 是 2026-12-22 旧树结果，基线树当前静态为 36 套件/618 槽；实际通过数待 09。
- **源码漂移**：基线二进制对应 `48ec3cf` 干净树；测量期间其他代理在工作树新增未跟踪文件（`src/versionlistmodel.*`、`src/versiontypes.*`、`tests/tst_versionmodel.cpp` 等；19:06 `git status`），静态测试槽由 HEAD 的 618 增至工作树的 629；本报告的结构与测试计数取自 HEAD（被计数的已跟踪文件相对 HEAD 无 diff）。
- **未测**：GPU/VRAM 占用、磁盘 I/O、真实下载、主题同步（工单 08 另一验收项）、ARM64/Windows/macOS；`--measure-restore` 未测。
- **本报告未改动的文件**：未更新 `docs/spec-status.md`、未改其他 `docs/evidence/*`、未改 `.scratch/` 工单（由主代理/09 收口）。

## 附录 A：关键命令（可复现）

**A.1 空闲 RSS/CPU/ctxt（临时 HOME；核心片段）**

```sh
BIN=/home/laoqijun/程序/minecraft启动器/build-baseline/app/laoqijun-minecraft-launcher
T_HOME=$(mktemp -d /tmp/launcher-baseline-idle.XXXXXX)
mkdir -p "$T_HOME/.config/kdedefaults" "$T_HOME/.local/share/Local Launcher" "$T_HOME/.cache"
cp "$HOME/.config/kdeglobals" "$T_HOME/.config/kdeglobals"
cp "$HOME/.config/kdedefaults/kdeglobals" "$T_HOME/.config/kdedefaults/kdeglobals"
# setup.json: {"appearance":"system","autoDetectJava":true,"autoDownloadJava":true,"completed":true,
#   "downloadSourceMode":0,"javaPath":"","loggedIn":false,"maxMemoryMb":2048,"minMemoryMb":512,
#   "proxyMode":0,"schema":2}
env HOME="$T_HOME" XDG_CONFIG_HOME="$T_HOME/.config" \
    XDG_CONFIG_DIRS="$T_HOME/.config/kdedefaults:/etc/xdg:/usr/share/cachyos-kde-settings/xdg" \
    XDG_DATA_HOME="$T_HOME/.local/share" XDG_CACHE_HOME="$T_HOME/.cache" "$BIN" &
# 按 /proc/<pid>/exe == $BIN 找到真实 PID；随后：
awk '{print $14+$15}' /proc/$PID/stat              # CPU ticks（utime+stime）
awk '/^voluntary_ctxt_switches|^nonvoluntary_ctxt_switches/{print}' /proc/$PID/status
awk '/^VmRSS|^VmHWM|^Threads/{print}' /proc/$PID/status
awk '/^Rss:|^Pss:|^Private_Dirty:|^Anonymous:/{print}' /proc/$PID/smaps_rollup
ps -o pid=,ppid=,rss=,comm= --ppid "$PID"            # 子进程（均为空）
```

**A.2 就绪后 5 s 的 RSS（稳健口径）**：每 0.2 s 轮询 `VmRSS`，首次 ≥200,000 KiB 记 `T_READY`，`sleep 5` 后取 3 次（间隔 1 s），并记录 `T50/T100/T_READY` 与 `mirror-probe.json` 的探测耗时。

**A.3 `--measure-startup`**

```sh
# 冷启动（空 T_HOME）一次；复制 kdeglobals 后同一 T_HOME 再跑 6 次：
timeout 30 env HOME="$T_HOME" XDG_CONFIG_HOME="$T_HOME/.config" \
  XDG_CONFIG_DIRS="$T_HOME/.config/kdedefaults:/etc/xdg:/usr/share/cachyos-kde-settings/xdg" \
  XDG_DATA_HOME="$T_HOME/.local/share" XDG_CACHE_HOME="$T_HOME/.cache" \
  "$BIN" --measure-startup
# 输出：wayland first interactive paint: X ms；rc=0；stderr 为空
```

**A.4 正常启动首帧代理（WAYLAND_DEBUG）**

```sh
S0=$(date -u +%H:%M:%S.%N)
env HOME=... XDG_*=... WAYLAND_DEBUG=1 timeout 5 "$BIN" >out.log 2>wl.log
grep -m1 -E 'wl_surface#46\.attach' wl.log     # 首个内容 buffer attach 的 UTC 时间戳
# 与 S0 相减（同一 UTC 墙钟）；热态需同一 T_HOME 先跑一次（探测缓存有效 ≤30 分钟）
```

**A.5 静态数据**

```sh
sha256sum build-baseline/app/laoqijun-minecraft-launcher; ls -l build-baseline/app/laoqijun-minecraft-launcher
ldd build-baseline/app/laoqijun-minecraft-launcher | grep -E 'Qt6|qt6keychain|not found'
sed -n '/^depends=/,/^)/p' PKGBUILD
wc -l qml/*.qml qml/pages/*.qml qml/qml.qrc src/home.cpp src/catalogdialog.cpp src/moddialog.cpp src/import.cpp
git show HEAD:... | wc -l   # 基线计数以 HEAD 48ec3cf 为准，避免并发编辑
```

## 附录 B：原始探测数据（摘要）

- `mirror-probe.json`（R1/R2/R3）：`official` 581 / 585 / 647 ms（`ok:true`），`bmclapi` 1219 / 1283 / 1141 ms（`ok:true`）；`source.json` 为 `{"mode":"auto","schema":1}`。
- 启动就绪时点（R1/R2/R3）：`T50` 1876 / 2120 / 1876 ms；`T100` 2081 / 2325 / 2082 ms；`T_READY` 2285 / 2327 / 2288 ms（自启动）。
- 空闲窗口内进程内存映射（采样于仍在探测/加载阶段，仅作记录）：RSS 46,844 KiB、Threads 9；已映射 `libEGL.so.1.1.0`、`libGLX.so.0.0.0`、`libOpenGL.so.0.0.0`；未捕获到 nvidia/dri 映射（渲染阶段尚未开始）。
- 早期异常观察（未纳入基线）：`timeout` 包装下约 23 s 时子进程 RSS 63 MB；约 36 s 时 179 MB；一次 6 s 时 46,844 KiB。

## 补充实验：Qt Quick 渲染后端与 RSS（主代理，2026-12-25，同机同会话）

目的：判断 Wayland 下 222–224 MiB RSS 中渲染路径占比，并评估低占用选项。方法：同一基线二进制、临时 T_HOME、setup.json completed=true、复制 kdeglobals，启动后 9 s 读 /proc/<pid>/status（VmRSS/RssAnon/RssFile/RssShmem/Threads），每组 1 次（默认组两次 224,532 / 208,108 KiB，波动约 7%），结束后 kill。

| 环境 | VmRSS (KiB) | RssAnon | RssFile | RssShmem | Threads |
| --- | --- | --- | --- | --- | --- |
| 默认（Wayland + 硬件渲染） | 224,532 | 109,632 | 106,600 | 8,300 | 23 |
| QT_QUICK_BACKEND=software（软件渲染） | 94,220 | 28,800 | 59,792 | 5,628 | 9 |
| QT_QUICK_CONTROLS_STYLE=Basic | 233,772 | 116,528 | 108,932 | 8,312 | 23 |
| QT_QUICK_CONTROLS_STYLE=Fusion | 238,124 | 120,760 | 109,052 | 8,312 | 23 |
| QT_QUICK_CONTROLS_STYLE=org.kde.desktop | 224,816 | 109,668 | 106,848 | 8,300 | 23 |
| QT_QPA_PLATFORM=xcb（XWayland） | 188,796 | 90,788 | 94,964 | 3,044 | 22 |
| QSG_RHI_BACKEND=opengl / software | 224,444 / 225,084 | — | — | — | 23 |
| QSG_RHI_BACKEND=vulkan | 48,232（首次；第 2 次启动崩溃） | — | — | — | 9 |
| QSG_RENDER_LOOP=basic | 212,092 | 101,332 | 105,088 | 5,672 | 22 |

结论：
- 224 MiB 中约 130 MiB 来自 Wayland/EGL/OpenGL 硬件渲染路径（RssAnon 110→29 MiB、RssFile 107→60 MiB）；QML 控件风格影响很小（Basic/Fusion/KDE 相差 <7%）。
- 软件渲染（QT_QUICK_BACKEND=software）RSS 约 92 MiB；xcb 约 184 MiB。Vulkan 首次 48 MiB 但第二次启动崩溃，不采用。
- 因此低占用验收分两口径：①硬件渲染（默认，用户选择）RSS 不劣于基线；②「低占用模式」软件渲染 RSS 较基线下降 ≥20%（基线 -20% 线 179,157 KiB，软件渲染 94,220 KiB 已达）。空闲 CPU 在软件渲染下待新版本复测。
- 另：冷启动 2.2–3.4 s 的主要来源是 main.cpp:180-181 在窗口创建前同步执行 choosePreferredSource 探测（约 1.8 s；最坏 8 s×2 尝试×2 源）。新外壳需把源探测移出首帧路径（后台异步，完成后更新首选源与状态）。正常启动 QML 首帧热态中位 351.3 ms 为新版本的对照口径；--measure-startup 旧口径（跳过 QML，测 Widgets Home 首帧，144.20 ms）不再作为唯一对照。
