# 03: 本机 Client ID 与持久化登录

**What to build:** 项目自有微软 Client ID 只在本机生效、不进入公开仓库；补齐 ADR-0003 / 工单 36 的凭据持久化与多账号。

**Status:** ready-for-agent

**关联:** [ADR-0003](../../../docs/adr/0003-microsoft-oauth-and-encrypted-credentials.md) · [工单 36](../../qt-minecraft-launcher/issues/36-microsoft-login-experience.md)

## 验收条件

- [x] `scripts/setup-local-client-id.sh` 生成本机未跟踪 `src/auth_local.h`（`.gitignore` 排除）；`auth.cpp` 优先使用它，`LAUNCHER_MS_CLIENT_ID` 可覆盖；仓库与提交历史不含该 ID。
- [x] 刷新令牌持久化：优先 QtKeychain/KWallet，不可用时 AES-GCM 本地加密文件（随机密钥存 0600 文件），界面标明保护级别；退出登录删除凭据。
- [x] 令牌过期自动静默刷新；刷新失败要求重新登录或手动改选离线，绝不自动切离线。
- [x] 多个微软账号与自定义离线账号并存、切换、记住上次选择；令牌/授权码不进入界面、日志、诊断或下载请求。
