# 06: 构建与验证

**What to build:** 全量构建、运行测试套件，并做真实桌面与网络验证。

**Status:** ready-for-agent

## 验收条件

- [x] `qmake6 launcher.pro && make` 通过；`scripts/check.sh` 通过（含全部 QtTest）。
- [x] 核对 `git status` 与 `git diff`：公开仓库不含 Client ID、令牌或代理凭据。
- [ ] 在真实 KDE Wayland 会话中验证主题跟随、`.desktop` 入口、启动耗时与首次运行引导流程。
- [ ] 真实验证下载提速（含 ≥8 MB 文件分块、429 降级、代理）与登录持久化；未验证项如实记录。

## 实施记录

- `scripts/check.sh` 31 套测试全部通过（0 failed；2 套原有 skip）；`git grep` 确认 Client ID 仅存在于被忽略的 `src/auth_local.h`。
- 真实 KDE Wayland 主题、`.desktop` 安装入口、真实网络大文件分块与真实微软账号持久化登录仍需人工实测。
