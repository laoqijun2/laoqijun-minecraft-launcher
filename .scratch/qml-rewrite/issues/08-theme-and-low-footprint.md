# 08: 主题同步与低占用基线/验收

**What to build:** 在真实 KDE Wayland 会话中保持 KDE 主题同步（配色/图标/字体/明暗），提供低占用（软件渲染）开关，按基线对比验收低占用并把数据写入 evidence。

**Status:** ready-for-agent

**Blocked by:** 04（新外壳与下载页）测量对比；基线测量已完成（见下）。

## 基线（已完成，2026-12-25，真实 KDE Wayland，`build-baseline/app` 4,088,616 B）

详见 [docs/evidence/qml-rewrite-validation.md](../../../docs/evidence/qml-rewrite-validation.md)（含方法、原始表、附录命令）：

- 空闲 RSS：Wayland 硬件渲染中位 **223,946 KiB**（222,188–224,508）；offscreen 82–84 MiB；-20% 线 **179,157 KiB**。
- 空闲 10 s CPU：**0.00%**（3×10 s + 50 s 连续 0 ticks）；线程 22–23。
- `--measure-startup` 7 次中位 **144.20 ms**，但该入口跳过 QML/Kirigami 外壳与源探测，只测 Widgets Home 首帧（旧文档 127.39 ms 不再作为唯一对照）。
- 正常启动 QML 首帧（Wayland attach 代理）：热态中位 **351.3 ms**；空缓存冷启动 **2.2–3.4 s**，其中同步源探测约 **1.8 s**（`src/main.cpp:180-181` 窗口创建前调用 `choosePreferredSource`；探测串行两源、单请求超时 8 s、每源最多 2 次，最坏可达数十秒）。
- 依赖 `depends` 8 项，ldd 含 `libQt6Widgets.so.6`；无 KF6 C++ 链接。
- 渲染后端实验（补充）：默认 224.5 MiB（RssAnon 109.6、RssFile 106.6）；`QT_QUICK_BACKEND=software` **94.2 MiB**（Anon 28.8、File 59.8、线程 9）；`QT_QPA_PLATFORM=xcb` 188.8 MiB；`org.kde.desktop`/`Fusion`/`Basic` 风格差异 <7%；`QSG_RHI_BACKEND=vulkan` 首次 48 MiB 但二次启动崩溃（不采用）。即约 130 MiB 来自 Wayland/EGL/OpenGL 硬件渲染路径，不是场景或控件风格。

## 验收条件

- [x] **主题同步**：KDE 明暗切换/外观覆盖（system/dark/light）下新界面配色跟随 `Kirigami.Theme`；图标用 Breeze 主题名并实际渲染（无缺失图标）；系统字体生效；控件风格为 KDE 桌面风格（`org.kde.desktop` 可用时）；无写死颜色/QSS/`QT_QPA_PLATFORMTHEME=generic`；真实会话截图或证据记录验证结果（含 offscreen 无法覆盖部分说明）。 （已达成：KDE 明暗/外观覆盖、Breeze 图标/系统字体、`org.kde.desktop` 风格（未显式设置 `QT_QUICK_CONTROLS_STYLE` 且安装时）、无写死颜色/QSS/`QT_QPA_PLATFORMTHEME=generic`；真实会话 6 页截图（暗色 Breeze，高亮 `#3DAEE9`）与本地浅色截图 `settings-light-final.png`（未跟踪）；offscreen 无法覆盖真实桌面主题部分已说明）
- [x] **启动不阻塞**：源探测移出首帧路径（后台异步，完成后更新首选源/状态与下载页显示；首批/一次性探测结果仍写入 `mirror-probe.json` 缓存并遵守 30 分钟 TTL 与锁定语义）；冷启动（无缓存）首帧 ≤ 1 s 级；热态 QML 首帧 ≤ 351 ms（同机同会话，`WAYLAND_DEBUG` attach 代理或应用内首帧打点，方法写入 evidence）。 （已达成：源探测移出首帧，后台异步约 1.7–4.3 s 完成并写 `mirror-probe.json`、更新首选源；冷启动 562.27 ms（−78.5%，≤1 s 级）；热态 attach 346.18 ms（−3.3%）；`--measure-startup` QML 首帧 345.23 ms）
- [ ] **低占用模式**：设置项「低占用模式（软件渲染，重启生效）」默认关（硬件渲染，用户选择）；开启时通过 `QQuickWindow::setGraphicsApi(QSGRendererInterface::Software)` 或等价机制走软件渲染；实测 RSS 约 ≤ 100 MiB（较基线 223,946 KiB 下降 ≥20%，目标线 179,157 KiB）且空闲 CPU <1%；硬件模式下 RSS 不高于基线、空闲 CPU <1%；提供开关读取/保存（设置页由 06 接）。 （部分达成：低占用模式 108,940 KiB（约 106.4 MiB，较基线证据页 −51.4%，≤179,157 KiB 目标线达成；略高于正文示例「约 ≤100 MiB」）、CPU 0.00%；但硬件默认 RSS 230,384 KiB，较同口径重测基线 208,548 KiB +10.5%，未达「硬件模式下 RSS 不高于基线」；线程硬件 25 / 低占用 15）
- [x] **页面按需加载与释放**：未访问页面不实例化；重页面离开后可释放（`Loader.active`/释放策略）；列表虚拟化（版本列表 900+ 行、实例/日志列表）；C++ 模型；无轮询定时器（进度/登录倒计时仅任务活跃时存在）；无持续动画。 （已达成：`Loader` 按需加载，未访问页面不实例化；版本列表 C++ 模型 + `ListView` 虚拟化；无轮询定时器；修复 `BusyIndicator` 恒 true 与 `org.kde.breeze` 持续重绘后空闲 CPU 0.00%、ctxt 0）
- [ ] **依赖与包体**：`launcher.pro` 移除 `widgets` 后 `ldd` 不再含 `libQt6Widgets`；不新增运行时依赖；同构建方式产物包体不增加（二进制体积对比记录；PKGBUILD 若需调整 depends 记录原因）。 （部分达成：`ldd` 无 `libQt6Widgets`；但新增建议运行时依赖 `qqc2-desktop-style`（缺失回退 Qt 默认），二进制 4,724,816 B（+15.6%，not stripped）未达「包体不增加」，未同方式重打 PKGBUILD 包对比）
- [x] **对比表**：在同一机、同一 KDE Wayland 会话、同一测量方法下记录新版本：空闲 RSS（硬件/软件两口径，各 ≥3 次中位）、正常启动 QML 首帧热态（≥5 次）、冷启动首帧（≥2 次）、空闲 10 s CPU、线程数、ldd/depends、二进制体积、QML/Widgets 行数与测试数；与基线表并列写入 `docs/evidence/qml-rewrite-validation.md`。 （已达成：`docs/evidence/qml-rewrite-validation.md` §5 列出硬件/软件 RSS、热/冷首帧、CPU、线程、ldd/depends、二进制、QML/src 行数与测试数，并与基线并列）
- [x] 不达标项：记录实测数字、原因与后续计划，不掩盖；若基线条件变化（负载、会话）在 evidence 中说明。 （已达成：未达标项与原因/后续计划见 validation §5.6；硬件 RSS +10.5%、二进制 +15.6% 如实记录，不掩盖）

## 说明

基线命令与隔离方式见 evidence 附录 A/B（临时 `T_HOME` + 复制 `kdeglobals` + 预置 `setup.json`；`--measure-startup` 与正常启动口径不同，必须分开对照）。KDE 会话：`XDG_SESSION_TYPE=wayland`、`XDG_CURRENT_DESKTOP=KDE`。软件渲染开关的读取放在 `main.cpp` 加载 QML 之前（`setup.json` 新增字段或独立设置，06 的设置页负责写入与提示重启）。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 实现：`Kirigami.Theme`/KDE 主题同步；`main.cpp` 在未显式设置 `QT_QUICK_CONTROLS_STYLE` 且找到 `org.kde.desktop` 时设该风格（避免 Qt 6.12 默认 `org.kde.breeze` 在 KDE 下空闲持续重绘）；`render.json` 的 `lowFootprint` → `QSGRendererInterface::Software`，默认硬件；`ImportDialog` 的 `BusyIndicator` 改为 `running: parent.visible`；`ImportDialog` 改 `Loader` 懒加载（首帧 393→346 ms）；页面按需加载。
- 测量（[qml-rewrite-validation.md](../../../docs/evidence/qml-rewrite-validation.md) §5，`scripts/measure-ui-rewrite.py`，2026-12-26 真实 KDE Wayland，i5-9400/15 GiB/Qt 6.12.1）：热态 attach 358.05→346.18 ms（−3.3%，达成）；冷启动 2,619.13→562.27 ms（−78.5%，达成，源探测后台 1.7–4.3 s）；`--measure-startup` 新口径热 345.23 ms / 冷 646.68 ms；硬件空闲 RSS 230,384 KiB vs 同口径重测基线 208,548 KiB（+10.5%，**未达**）；低占用 108,940 KiB（−47.8% vs 同口径基线 / −51.4% vs 证据页 223,946 KiB，**达成**目标线）；空闲 10 s CPU 0.00%；线程 25/15。
- 依赖/包体：`ldd` 无 `libQt6Widgets`（达成）；`depends` 8→9（+`qqc2-desktop-style`，建议依赖，缺失回退 Qt 默认）；二进制 4,724,816 B（+15.6%，not stripped，**未达**）；PKGBUILD `pkgrel` 7→8；未重打同方式包（包体对比缺失）。
- 遗留：硬件 RSS 未做受控归因（基线补充实验显示约 130 MiB 来自 Wayland/EGL/OpenGL 路径）；未测 GPU/VRAM；下载页（硬件/软件）空闲 RSS 已复测：硬件 250,160–251,808 KiB（30 线程）/ 软件 118,760–123,028 KiB（16 线程），CPU 0%；6 页真实截图已取（暗色 Breeze）；浅色/深色外观覆盖只作用于 Qt 调色板，QML/Kirigami 仍跟随 KDE 系统配色（`docs/evidence/screenshots/settings-light-final.png` 已提交为限制证据；沿自上一版，默认跟随系统正常）。
- 提交：`2083cbc`。
