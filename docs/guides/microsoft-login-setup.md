# 让启动器用自己的微软账号登录：应用注册与白名单申请教程

这份教程给**启动器开发者/账号持有人**办理项目自己的 Microsoft 应用和 Mojang 白名单。完成后，普通玩家只需在启动器点「登录微软账号」，在微软官方页面输入自己的微软账号和password即可启动游戏；**不需要每个玩家自己注册应用或填写 Client ID**。

> **先说明一个安全边界**
> 启动器**不会**收集或保存你的 Microsoft 账号password，也不做自建的账号/password输入框或登录表单。微软和 Minecraft 都要求通过微软官方登录页完成 OAuth 认证；BakaXL 那样「用自己的账号登录」的体验，是项目注册一个应用、把它的 Client ID 内置进启动器，让玩家在微软官方页面登录。微软账号password只会输入给微软。

背景与工单：[工单 36 · 微软账号登录体验](../../.scratch/qt-minecraft-launcher/issues/36-microsoft-login-experience.md)

## 准备工作

- 一个个人 Microsoft 账号（用于登录 Azure/Entra 门户和注册应用）。
- 一个 Azure 账号与默认 Entra 目录（可使用免费 Azure 账号；无需付费订阅）。只有注册应用需要它，普通玩家不需要。
- 一个拥有 Minecraft Java 版游戏资格的测试账号（由账号持有人使用）。
- **不要准备/发送**：Microsoft 账号password（任何步骤都只在微软页面输入）、client secret、访问令牌、授权码、Cookie、带凭据的截图或抓包。

## 第 1 步：注册 Microsoft Entra 应用（拿 Client ID）

官方步骤参考：[Register an application in Microsoft Entra ID](https://learn.microsoft.com/en-us/entra/identity-platform/quickstart-register-app)。

1. 登录 [Microsoft Entra 管理中心](https://entra.microsoft.com)（或 [Azure 门户](https://portal.azure.com)）。若用个人 Microsoft 账号登录后看到「需要交互 / AADSTS16000：… does not exist in tenant 'Microsoft Services'」，是因为该个人账号还没有归属的 Entra 目录；按引导创建免费 Azure 账号/默认目录，或改用已有租户的管理员账号登录后重试。注册页右上角显示的是工作/学校账号（例如 `admin@…onmicrosoft.com`）时，只要这是你自己的租户就可以继续。
2. 左侧进入 **Entra ID（Microsoft Entra ID）→ 应用注册（App registrations）→ 新注册（New registration）**。
3. **名称（Name）**：起一个中性名称，例如 `Local Launcher` 或 `方块启动器`。建议不要包含「我的世界」、Minecraft、Mojang、Microsoft、Xbox、Live 等字样（社区经验，非官方条文；避免在微软授权页与 Mojang 审核中被误认为官方应用）。名称以后可改，但最好从一开始就与白名单申请表保持一致。
4. **支持的账户类型（Supported account types）**：选 **仅个人 Microsoft 账户（Personal Microsoft accounts only）**。Minecraft Java 版玩家用的是个人 Microsoft 账号，启动器也使用只接受个人账号的 `consumers` 地址，两者一致。**不要**选「仅此组织目录（单租户）」或「仅 Microsoft Entra 租户」，否则个人微软账号无法登录。若选「任何 Entra ID 租户 + 个人 Microsoft 账户」，门户会提示「End users cannot grant consent to newly registered multitenant apps without verified publishers. 添加 MPN ID 以验证发布者」：这是对新注册**多租户**应用未验证发布者的用户同意限制，工作/学校账号在其它租户中可能被要求管理员同意；个人项目通常没有 MPN，不必做发布者验证。已注册的应用可在 **清单（Manifest）** 中把 `signInAudience` 改成 `PersonalMicrosoftAccount` 并保存，退出多租户（Client ID 不变）；本教程后文的白名单申请也不要求发布者验证。
5. **重定向 URI（Redirect URI）**：平台选 **公共客户端/本机(移动和桌面)**，在右侧输入 `http://localhost`（不带端口、路径和查询参数）。如果注册页的输入框不接受 `http://localhost`，可以先留空注册，按第 2 步在「身份验证」里补；**不需要**添加 Web/单页应用平台。
6. 点击 **注册（Register）**。在应用的「概述」页复制 **Application (client) ID**（一串 GUID，形如 `00000000-0000-0000-0000-000000000000`）。这就是之后交给启动器的 Client ID——它是**公开标识，不是密钥**。
7. **不要**在「证书和密码（Certificates & secrets）」中创建客户端密码/密钥。桌面应用是公共客户端，不需要也不能使用 secret。

## 第 2 步：配置回环重定向和公共客户端

微软对桌面应用的官方建议是使用系统浏览器和 `http://localhost` 回环地址；环回地址的**端口在匹配时被忽略**，且重定向 URI **不能带查询参数**（参见 [Redirect URI 规则](https://learn.microsoft.com/en-us/entra/identity-platform/reply-url)）。

1. 在应用页面的 **管理 → 身份验证（Authentication）** 中检查是否已有 **移动和桌面应用程序（Mobile and desktop applications）** 平台；没有则选择 **添加平台（Add a platform）** 后添加。
2. 选择 **移动和桌面应用程序（Mobile and desktop applications）**。
3. 添加自定义重定向 URI：`http://localhost`（只填 scheme、主机；不要带端口、路径或 `?` 查询参数）。**只使用这一个平台即可**：授权码 + PKCE 的环回回调与设备码回退都不需要 Web 平台或客户端密钥。
4. 如门户不接受自定义的 `http://localhost`，请按官方 [Redirect URI 规则](https://learn.microsoft.com/en-us/entra/identity-platform/reply-url) 的说明，在应用清单中设置 `replyUrlsWithType` 的 loopback 项（`http://localhost`），不要改成 `https://` 或外网地址。
5. 在同页面的 **高级设置（Advanced settings）** 中，将 **允许公共客户端流（Allow public client flows）** 设为 **是（Yes）**。启动器提供显式的「设备码登录」按钮，并在浏览器本机回调不可用时自动回退设备码流程（[设备码流程文档](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-device-code)）。
6. 保存。应用不需要预先在门户里添加 API 权限或 scope；启动器会在登录请求中带上 `XboxLive.signin` 与 `offline_access`。

> 说明：启动器已使用 `http://localhost:<随机端口>/` 作为本机回调，与这里登记的 `http://localhost` 一致（Microsoft Entra 对 localhost 回调忽略端口，路径需匹配，`http://localhost` 会归一化为 `/`）。若改为登记带路径的 URI（如 `http://localhost/callback`），需同步修改 `src/authfetch.cpp`。登录方式基于公共客户端授权码 + PKCE（[官方流程](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-auth-code-flow)），刷新令牌用于跨重启保持登录（[刷新令牌说明](https://learn.microsoft.com/en-us/entra/identity-platform/refresh-tokens)）。

## 第 3 步：向 Mojang 申请 Minecraft 应用白名单

Mojang 要求**新接入 Minecraft Java 版游戏服务 API 的第三方应用**由人工审核后加入白名单；没有获批的应用无法完成真实的 Minecraft 登录/资格确认。官方没有公布审核时长，也没有「个人自用免审核」的说明（[官方帮助文章](https://help.minecraft.net/hc/en-us/articles/16254801392141)，也可通过 [aka.ms/AppRegInfo](https://aka.ms/AppRegInfo) 打开）。

1. 打开 [官方帮助文章](https://help.minecraft.net/hc/en-us/articles/16254801392141)，找到并打开其中的申请表单（[aka.ms/mce-reviewappid](https://aka.ms/mce-reviewappid)）。
2. 按表单填写：
   - **Application (client) ID**：第 1 步复制的 GUID。务必与 Azure 应用完全一致。
   - **应用名称**：与 Azure 应用名称一致。
   - **联系邮箱**：建议使用注册该 Azure 应用的 Microsoft 账号邮箱（社区经验）。
   - **应用用途**：简要说明是个人/开源的 Minecraft Java 版第三方启动器，玩家用自己的微软账号登录来启动**已合法拥有**的游戏；不分发游戏本体、不收集玩家 Microsoft 账号password。如有公开仓库/网站可附链接。
   - 其它字段按表单要求填写；没有把握的项按实际情况说明，不要编造。
3. 提交后等待审核。**不要**借用或冒用其他启动器的 Client ID，也不要重复提交无关应用。
4. 如果长时间未通过或被拒绝，可按官方文章中的联系方式（`enforce@minecraft.net`）咨询。

## 第 4 步：回来之后给我什么

把 **Application (client) ID** 给我（公开标识，不是密钥；可直接在对话里给出，用于内置为项目默认配置）。如使用个人账户应用，租户保持默认 `consumers` 即可，无需额外设置。

**不要发送**：

- Microsoft 账号password（永远只在微软页面输入）；
- 访问令牌、刷新令牌、授权码、Cookie、带凭据的截图或抓包；
- 客户端密钥/证书（本应用不会也不需要创建）。

可先按现有方式用环境变量做最小测试（不要写入仓库）：

```sh
LAUNCHER_MS_CLIENT_ID='你的 Application (client) ID' ./build/app/local-launcher
```

说明：这一步只检查「提供了 Client ID」，不代表白名单已获批；未获批时仍无法完成真实 Minecraft 资格确认。

## 第 5 步：获批后如何验证

1. 账号持有人在自己机器上运行构建好的启动器，点击「登录微软账号」。
2. 在打开的微软官方登录页输入自己的微软账号和password（只有微软看到password），同意授权；若本机无法监听环回回调，启动器会显示设备码并打开微软验证页。
3. 回到启动器，确认显示了你的 Minecraft 玩家名和「已连接微软账号」；选择已就绪的实例，点击启动游戏，进入主菜单后可核对左下角身份与所选一致（记录时不要包含令牌）。
4. 重启启动器后，如果已实现持久化（工单 36），应自动恢复上次的微软账号并在需要时静默刷新；刷新失败时按要求重新登录，不自动切到离线账号。

## 常见问题

| 现象 | 可能原因与处理 |
| --- | --- |
| `缺少项目自己的微软应用接入配置` | 启动器没有拿到 Client ID。检查设置/环境变量或内置配置。 |
| 打开 Entra 管理中心就提示「需要交互」/`AADSTS16000`，或无法访问注册页 | 当前登录的是没有 Entra 目录归属的个人微软账号。改用你自己的租户管理员账号登录（如 `admin@…onmicrosoft.com`），或先创建免费 Azure 账号/默认目录。 |
| 页面顶部提示「End users cannot grant consent to newly registered multitenant apps without verified publishers. 添加 MPN ID 以验证发布者」 | 应用被注册成了多租户（支持任何 Entra ID 租户 + 个人账户）。Minecraft 登录只需要个人 Microsoft 账号：把支持的账户类型改为「仅个人 Microsoft 账户」（Manifest 中 `signInAudience` 设为 `PersonalMicrosoftAccount`）即可，不必验证发布者或填写 MPN ID。若刻意保留多租户供工作/学校账号使用，才需要考虑管理员同意或发布者验证。 |
| `AADSTS50011` / 重定向 URI 不匹配 | Azure 应用里登记的回环 URI 与启动器请求不一致。确认登记的是 `http://localhost`（无查询参数）；实施完成后启动器会使用同样的地址。 |
| Minecraft 登录/资格步骤返回 `403`，页面提示应用未获批准或 `Invalid app registration` | 应用未加入 Mojang 白名单、尚未获批，或使用了错误的 Client ID。等待审核/确认 ID；启动器应把「未获白名单」与「账号没有 Java 版」区分提示。 |
| `AADSTS700016` / 租户或账户类型错误 | 应用的「支持的账户类型」不是个人 Microsoft 账号，或租户配置不一致。使用「仅个人 Microsoft 账户」并保持 `consumers`。 |
| 浏览器登录后无法回调本机 | 本机防火墙或环境不允许监听环回端口；可等待设备码回退（需 Azure 应用已开启「允许公共客户端流」）。 |
| 登录成功但启动时提示无游戏资格 | 测试账号需真正拥有 Minecraft Java 版；Xbox Game Pass 的账号可能没有 `entitlements` 里的所有权记录。换用已购买 Java 版的账号。 |

## 官方参考

- [Register an application in Microsoft Entra ID](https://learn.microsoft.com/en-us/entra/identity-platform/quickstart-register-app)
- [Redirect URI (reply URL) best practices and limitations](https://learn.microsoft.com/en-us/entra/identity-platform/reply-url)
- [Microsoft identity platform and OAuth 2.0 authorization code flow](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-auth-code-flow)
- [Microsoft identity platform and OAuth 2.0 device authorization grant](https://learn.microsoft.com/en-us/entra/identity-platform/v2-oauth2-device-code)
- [Refresh tokens in the Microsoft identity platform](https://learn.microsoft.com/en-us/entra/identity-platform/refresh-tokens)
- [Java Edition Game Service API Review or Application Process](https://help.minecraft.net/hc/en-us/articles/16254801392141)
- 项目内事实核查记录：`build/spec-evidence/auth-research/findings.md`（仅本地，被忽略）
