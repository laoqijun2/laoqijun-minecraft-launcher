# ADR-0005：本机未跟踪 Client ID 与 ADR-0003「普通玩家无需配置 Client ID」的显式冲突

[ADR-0003](0003-microsoft-oauth-and-encrypted-credentials.md) 决定：项目自己注册的微软应用 Client ID 作为项目公开配置内置到启动器，普通玩家无需每人注册应用或配置 Client ID；凭据只保存在系统凭据库或本地加密文件，且刷新失败绝不自动改用离线身份。

**冲突点**：2026-12-24 账号持有人提供了本机项目自有 Client ID，并明确要求「写死在本机代码里但同步到 GitHub 时不上传」。因此实际实现改为 `scripts/setup-local-client-id.sh` 生成被 `.gitignore` 排除的 `src/auth_local.h`（`auth.cpp` 优先读取，可用 `LAUNCHER_MS_CLIENT_ID` 覆盖），公开仓库与历史提交均不含该 ID；分发给其他玩家时仍需另行决定接入配置方式。这与 ADR-0003 中「作为项目公开配置内置、终端用户无需配置」的公开分发前提直接冲突，故单列本 ADR 记录偏差而非默默改写 ADR-0003。

**理由**：用户明确要求绝不把该 Client ID 发布到 GitHub；在本机开发、联测与凭据持久化实现阶段，未跟踪文件足以提供接入配置且能保持公开仓库的凭据卫生（见 `docs/evidence/integrated-validation.md` 第 4 节）。

**后果与后续**：
- 本机可用该 Client ID 发起官方登录流程，但真实微软账号登录、设备码与 Minecraft 白名单联测尚未验证（见 [工单 36](../.scratch/qt-minecraft-launcher/issues/36-microsoft-login-experience.md) 的 `needs-info` 状态）。
- 公开分发前必须重新讨论：是申请一个新的公开 Client ID 并在发行版中内置，还是由玩家自行配置；在此之前不能宣称「普通玩家无需配置 Client ID」已在公开分发中成立。
- ADR-0003 的其余约束（不读取/保存 Microsoft 账号password、刷新令牌加密持久化、刷新失败保持所选账号并要求重新登录、绝不自动切离线）继续有效并在本分支实现。
