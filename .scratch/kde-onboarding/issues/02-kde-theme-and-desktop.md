# 02: KDE 主题同步与桌面集成

**What to build:** 启动器跟随当前 KDE 桌面外观，并以标准 XDG 应用 ID 接入桌面会话。

**Status:** ready-for-agent

## 验收条件

- [ ] 移除 `src/main.cpp` 的 `QT_QPA_PLATFORMTHEME=generic` 回退；在真实 KDE 会话中复测启动耗时，若仍阻塞则记录证据并采用不阻塞的替代方案。
- [x] 移除硬编码深色 QSS，改为读取系统 `QPalette`/KColorScheme、Breeze 图标主题与系统字体；Kirigami 外壳跟随 KDE 主题。
- [x] 使用 XDG 应用 ID `org.laoqijun2.local-launcher`：`QGuiApplication::setDesktopFileName()`、安装 `.desktop` 文件、窗口 WMClass 与图标。
- [x] 尊重玩家显式设置的 `QT_QPA_PLATFORMTHEME` 与主题偏好，不强制覆盖。

## 实施记录

- 已在 offscreen 下测得首帧 90.48 ms（无 generic 回退）；真实 KDE Wayland 会话的启动耗时与主题跟随仍需人工复测。
