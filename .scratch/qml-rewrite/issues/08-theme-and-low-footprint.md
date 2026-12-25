# 08: 主题同步与低占用基线/验收

**What to build:** 在真实 KDE Wayland 会话中测量当前基线；确保新 QML 界面跟随 KDE 主题（配色/图标/字体/明暗）；以基线对比验收低占用，并把测量数据写入 evidence。

**Status:** ready-for-agent

**Blocked by:** 04（新外壳与下载页）测量对比；基线测量可立即开始。

## 验收条件

- [ ] **基线测量**（当前 `integration/kde-onboarding` 构建，KDE Wayland 会话）：空闲 RSS（启动后 5 s 稳定值，至少 3 次中位）、冷启动首帧（`--measure-startup` 7 次中位与冷启动）、空闲 10 s CPU 时间（`/proc/<pid>/stat` 差值）、安装后包体与运行时依赖（`ldd` 是否链接 Qt6Widgets、`PKGBUILD` depends）。结果先写入 `docs/evidence/qml-rewrite-validation.md`。
- [ ] **主题同步**：KDE 明暗切换/外观覆盖（system/dark/light）下新界面配色跟随 `Kirigami.Theme`；图标使用 Breeze 主题名并实际渲染（无缺失图标）；系统字体生效；控件风格为 KDE 桌面风格（若 `org.kde.desktop` 可用）；无写死颜色/QSS/`QT_QPA_PLATFORMTHEME=generic`；在真实会话截图或证据记录验证结果，含 offscreen 无法覆盖的部分说明。
- [ ] **低占用验收对比**（新构建，同机同会话，方法同基线）：空闲 RSS 较基线下降 ≥20%；冷启动首帧不慢于基线（约 127 ms，若新架构因 QML 页面更重需如实记录并说明）；空闲 10 s CPU <1%；无新增运行时依赖；包体不增加（删除 Qt6Widgets 链接为证据）；无持续动画定时器、无轮询（代码审查 + 空闲 CPU 佐证）；未访问页面不实例化（代码/日志佐证）。
- [ ] 不达标项：记录实测数字、原因与后续计划，不掩盖；若基线条件变化（负载、会话）在 evidence 中说明。
- [ ] 把低占用目标与实测写入 `docs/evidence/qml-rewrite-validation.md`，并同步 `docs/spec-status.md`。

## 说明

基线命令示例：`timeout 30 env HOME=$T_HOME ./build/app/laoqijun-minecraft-launcher --measure-startup`（以 launcher.pro TARGET 为准）；RSS 读 `/proc/<pid>/status` 的 VmRSS；CPU 读 `/proc/<pid>/stat` utime+stime。KDE 会话已确认 `XDG_SESSION_TYPE=wayland`、`XDG_CURRENT_DESKTOP=KDE`。
