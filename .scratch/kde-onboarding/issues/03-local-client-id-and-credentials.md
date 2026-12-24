# 03: 本机 Client ID 与持久化登录

**What to build:** 项目自有微软 Client ID 只在本机生效、不进入公开仓库；补齐 ADR-0003 / 工单 36 的凭据持久化与多账号。

**Status:** ready-for-agent

**关联:** [ADR-0003](../../../docs/adr/0003-microsoft-oauth-and-encrypted-credentials.md) · [工单 36](../../qt-minecraft-launcher/issues/36-microsoft-login-experience.md)

## 验收条件

- [x] `scripts/setup-local-client-id.sh` 生成本机未跟踪 `src/auth_local.h`（`.gitignore` 排除）；`auth.cpp` 优先使用它，`LAUNCHER_MS_CLIENT_ID` 可覆盖；仓库与提交历史不含该 ID。
- [x] 刷新令牌持久化：优先 QtKeychain/KWallet，不可用时 AES-GCM 本地加密文件（随机密钥存 0600 文件），界面标明保护级别；退出登录删除凭据。
- [x] 令牌过期自动静默刷新；刷新失败要求重新登录或手动改选离线，绝不自动切离线。
- [x] 多个微软账号与自定义离线账号并存、切换、记住上次选择；令牌/授权码不进入界面、日志、诊断或下载请求。

## Comments

- 集成分支收尾：`integration/kde-onboarding` @ `092be36`，最终验证 `scripts/check.sh` 34 套 / 668 passed / 0 failed / 2 项按设计跳过（`importzip` 真实包、`compat` 冻结缓存），`qmllint` 与 `desktop-file-validate` 均通过。证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md) 与 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)。
- 4 项验收条件全部 `[x]` 完成：本机未跟踪 `src/auth_local.h` 生成与覆盖优先级、QtKeychain/AES-GCM 凭据持久化及退出登录清理、令牌静默刷新与失败后要求重新登录或手动改选离线、多账号并存切换与凭据不进入界面/日志/诊断/下载请求。公开仓库与提交历史经 `git grep` / `git log --all -S` 核对不含 Client ID 或令牌；真实微软账号交互式 OAuth 持久化仍待测试账号验证，已如实记录在工单 06 与集成验证文档中。
