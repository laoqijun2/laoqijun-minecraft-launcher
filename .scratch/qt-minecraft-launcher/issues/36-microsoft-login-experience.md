# 36: 微软账号登录体验（项目内置接入、持久化与多账号）

**What to build:** 玩家在启动器里点一次「登录微软账号」，由微软官方登录页完成自己的微软账号验证，随后就能用自己的在线身份启动 Minecraft Java 版；**不需要每位玩家注册微软应用、申请白名单或填写 Client ID**。项目自己注册一个微软应用、拿到 Client ID 并获批 Minecraft 应用白名单，把该 Client ID 作为项目公开配置内置到启动器。已登录的微软账号跨重启保持，可与多个微软账号及自定义离线账号并存；令牌过期时自动静默刷新，刷新失败要求重新登录而不自动改用离线身份。

**Blocked by:** 16, 35；外部前置：项目自己的 Microsoft 应用 Client ID 与 Minecraft Java 版游戏服务白名单批准（由账号持有人按 [注册教程](../../../docs/guides/microsoft-login-setup.md) 办理）。

**Status:** needs-info

**规格关联** 用户故事 40–45、52 · C01、C02 · [ADR 0003](../../../docs/adr/0003-microsoft-oauth-and-encrypted-credentials.md)

## Why

工单 16 已经实现微软登录的协议流程（授权码 + PKCE、设备码回退、Xbox Live/XSTS/Minecraft 资格与档案确认、在线身份启动、取消/失败/脱敏），工单 35 已完成受控联测。但它目前只是「开发可测」：Client ID 只能通过环境变量提供，在线身份只在本次会话内存中，重启即回到离线账号，且没有多微软账号、刷新令牌、退出登录和设置入口。要让普通玩家像 BakaXL 那样只用自己的微软账号登录，启动器端和项目接入资格都要补齐。

## 具体验收条件（待实施与实测；当前未开始）

- [ ] 玩家无需配置：启动器内置项目自己的 Microsoft 应用 Client ID（可被本机设置/环境变量覆盖用于开发）；终端用户只看到「登录微软账号」，不需要填写 Client ID、tenant 或注册应用。
- [ ] 登录只经微软官方页面：系统浏览器（或确认后的内嵌官方登录页面）打开微软登录，玩家在**微软页面**输入自己的账号；启动器不提供 Microsoft 账号password输入框、不接收或保存 Microsoft 账号password，不内置任何第三方 Client ID。
- [ ] 项目自有应用注册与白名单：使用项目自己注册的 Microsoft Entra 公共客户端应用（个人 Microsoft 账号、无 client secret、授权码 + PKCE、环回地址为 `http://localhost`，端口忽略）；该应用已加入 Minecraft 应用白名单。未获批或未配置时给出可操作说明，而不是误报为「账号没有 Java 版」。
- [ ] 多微软账号与离线账号并存：账号选择器同时列出已保存的微软账号与自定义离线账号；可单独选择、切换、退出登录；记住上次选择并在重启后恢复。
- [ ] 持久化登录与自动刷新：刷新令牌只保存在系统凭据库（Linux libsecret/Secret Service、Windows 凭据管理器/DPAPI、macOS Keychain）；系统凭据库不可用时退回仅当前用户可读的本地加密文件（AES-GCM），界面标明当前保护级别；启动时或启动游戏前自动静默刷新；刷新失败保留所选账号并标记需重新登录，可重试、重新登录或手动改选离线，绝不自动改用离线身份。
- [ ] 安全与错误分类：令牌、授权码、刷新令牌不进入界面提示、日志、诊断或仓库；区分「应用未被白名单批准/403」「游戏资格未确认」「没有 Java 版」「网络失败」「应用配置缺失」等情况；不展示或复制原始错误中可能含凭据的参数。
- [ ] 接入指引：设置页或登录失败说明给出微软应用注册、Mojang 白名单申请步骤与官方链接（[注册教程](../../../docs/guides/microsoft-login-setup.md)）；不自动提交表单、不代填、不收集凭据。
- [ ] 真实联测（在项目应用获批、有游戏资格的测试账号可用后）：系统浏览器真实登录 → 确认游戏资格与档案 → 选择实例启动 → 进入可交互界面，核对玩家名一致；单独记录，不用可控响应的成功替代。

## 待账号持有人处理（外部前置）

1. 按 [docs/guides/microsoft-login-setup.md](../../../docs/guides/microsoft-login-setup.md) 完成 Microsoft Entra 应用注册，并把应用提交到 Mojang 的 Minecraft 应用白名单审核。
2. 把 **Application (client) ID** 交给开发侧（它是公开标识，不是密钥；不要提交 Microsoft 账号password、令牌、授权码、Cookie 或客户端密钥）。Client ID 属于项目的公开配置，不写入个人账号或凭据。
3. 准备一个拥有 Minecraft Java 版游戏资格、由你授权的测试账号用于真实联测；无需共享password，由账号持有人在浏览器中自行输入。

## Comments

### 2026-12-22 grill-with-docs 讨论结论

- **用户目标**：像 BakaXL 一样，普通玩家只用自己的微软账号登录，不需要每个人自己注册应用或配置 Client ID；项目负责注册自己的微软应用并申请白名单。完成资格前先停止实现，先写工单和教程。
- **已确定**：先完成启动器端改造，真实联测等资格；应用 Client ID 默认内置/项目公开配置（不再要求终端用户填写）；支持多个微软账号与离线账号并存；记住上次选择；持久化登录并**加密保存**凭据（优先系统凭据库，不可用时回退仅当前用户可读的本地加密文件）；令牌过期自动静默刷新，失败要求重新登录且不自动切离线；提供注册和白名单申请指引。
- **重要限制（已向用户说明）**：微软已不允许第三方应用直接收集 Microsoft 账号password做登录；桌面应用必须使用公共客户端的授权码 + PKCE，由微软官方页面完成认证。「像 BakaXL 那样用自己的账号密码登录」通过**项目自有 Client ID + 微软官方登录页**实现，微软账号password只输入给微软，启动器不读取、不保存、不代填。
- **事实核查**：见 `build/spec-evidence/auth-research/findings.md`（官方 Microsoft Learn 与 Mojang 帮助中心引用，2026-12-22）。关键点：新的 Minecraft 游戏服务接入应用必须由 Mojang 人工加入 allow list（`aka.ms/mce-reviewappid`）；官方未公布审核时长与个人自用豁免；`http://localhost` 环回端口在匹配时忽略且不能带查询参数；`src/authfetch.cpp` 曾使用 `127.0.0.1:port/callback` 导致 `invalid_request: redirect_uri`，已改为 `http://localhost:<随机端口>/` 与登记的 `http://localhost` 对齐（见 `tests/tst_authloopback.cpp`）；未获批时 Minecraft 登录可能返回 403，需与「没有 Java 版」区分；刷新令牌公共客户端默认约 90 天并会轮换。
- **下一步**：账号持有人按 [注册教程](../../../docs/guides/microsoft-login-setup.md) 完成应用注册与白名单申请后，把 Client ID 交给开发侧；届时确认是否使用系统浏览器（官方推荐，现有实现）或应用内嵌官方登录页，将本工单转为可实施并完成真实联测。

### 2026-12-24 grill-with-docs 讨论结论

- 账号持有人已提供本机项目自有 Microsoft Entra Client ID（写入被忽略的 `src/auth_local.h`，不随公开仓库分发）；**真实设备码登录、Minecraft 应用白名单是否获批与真实账号联测尚未实测生效**，因此本工单保持 `needs-info`，等待白名单结果与账号持有人授权的测试账号后再做真实联测。
- 与 12-22 结论的差异：用户要求该 Client ID **写死在本机代码里但同步到 GitHub 时不上传**。因此改为 `scripts/setup-local-client-id.sh` 生成本机未跟踪 `src/auth_local.h`（`.gitignore` 排除），`auth.cpp` 优先使用它并保留 `LAUNCHER_MS_CLIENT_ID` 覆盖；公开仓库不含该 ID。后续在公开分发前若改为内置，需要另行决策。
- 凭据持久化、自动刷新与多账号实现见 [kde-onboarding/03](../../kde-onboarding/issues/03-local-client-id-and-credentials.md)。
- 公开分发与 ADR-0003「普通玩家无需配置 Client ID」的冲突及后果见 [ADR-0005](../../../docs/adr/0005-local-client-id-conflict.md)。
