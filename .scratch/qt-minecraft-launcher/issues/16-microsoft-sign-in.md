# 16: 微软登录与失败恢复

**What to build:** 玩家从账号选择器进入系统浏览器完成微软登录，经官方服务确认游戏资格后以选定身份启动。失败时可重试或主动选择其他账号。

**Blocked by:** 03

**Status:** ready-for-agent

**规格关联** 用户故事 40、41、42 · C01

- [x] 使用项目自己的应用接入配置，系统浏览器承接登录。验证成功后能选中对应游戏身份并启动已就绪实例。
- [x] 覆盖取消授权、登录请求失败、无法确认资格和缺少项目接入配置。每种情况都能说明原因，玩家可重试或手动改选，绝不自动改用离线身份。
- [x] 身份验证信息仅发送至相应官方服务。窗口提示、日志和可复制内容不暴露凭据。
- [x] 用可控官方响应和虚构凭据从统一入口验证登录、重试与身份切换，核对实际请求及启动身份。正式应用资格下的真实联测由工单 35 验收。

## Comments

### 实现（2026-12-22，Linux AMD64 / Qt 6.12.1）

- 新增 `src/auth.h` / `src/auth.cpp`：微软登录的应用接口 `MicrosoftAuth`，与首页共用同一入口。流程分两段：先用系统浏览器取得微软访问令牌（优先授权码 + PKCE + 本机环回回调，无法建立回调时改用设备码），再依次经 Xbox Live、XSTS、Minecraft 官方服务换取游戏身份，并通过 `entitlements/mcstore` 与 `minecraft/profile` 确认资格、读取档案。
- 接入配置只来自项目自己的应用注册：环境变量 `LAUNCHER_MS_CLIENT_ID` 与 `LAUNCHER_MS_TENANT`（默认 `consumers`），启动器不内置任何第三方 Client ID。`clientId` 为空时不发出任何请求，只说明缺少接入配置；正式登录还要求应用登记在 Minecraft 应用白名单（规格 Further Notes）。
- 网络取数、系统浏览器、本地回调都是可注入接缝，做法与 `downloadfetch` 一致：真实实现放在 `src/authfetch.cpp`（Qt Network / `QDesktopServices` / `QTcpServer`），仅主程序链接；测试套件注入录制响应，不链接 Qt Network、不联网。
- 凭据去向：登录实现只接受 `msauth::officialHosts()`（`login.microsoftonline.com`、`user.auth.xboxlive.com`、`xsts.auth.xboxlive.com`、`api.minecraftservices.com`）的 HTTPS 地址；非官方地址在本地拒绝，请求不会发出。请求重定向由 `authHttpFetch` 显式处理，`redirectKeepsCredentialsSafe()` 只允许同一官方主机内的 GET 重定向，跨主机、降级为 http 或非 GET 一律不跟随，`Authorization` 头与请求体不会离开原主机。设备码的 `verification_uri` 必须先通过 `isOfficialVerificationUri()`（微软 HTTPS 官方域名）才会显示与打开。微软令牌只出现在发往 Xbox Live 的令牌交换请求体，Minecraft 令牌只作为 Bearer 发给 Minecraft 官方服务。
- 失败恢复：`MicrosoftAuthFailure` 区分取消、请求失败、响应无法识别、资格未确认与缺少接入配置；`reason`/`suggestion` 均经 `redactSecrets()` 脱敏，且不复述官方错误文本或回调地址里的原始参数（授权码、state、error 参数不会出现在界面、日志或复制内容中）。首页登录失败只显示原因与恢复建议并保留原选择，绝不自动改用离线身份；可重新登录（重试）或手动改选离线账号。
- 首页接入：账号下拉框新增「微软账号」项（仅本次会话，不写入 `accounts.json`，启动器不保存刷新令牌；重启恢复上次离线选择）；选中在线身份时离线玩家名只读，启动参数 `--username`、`--uuid`、`--accessToken`、`--userType msa`、`--xuid`、`--clientId` 来自确认过的在线身份；`LaunchRequest` 新增可选字段，离线启动语义不变。
- 退出与取消安全：登录在后台线程执行，登录对象由窗口与后台任务共享持有；设备码/阶段提示通过 `QPointer` 守卫排队回界面线程，窗口关闭后任务自行取消收尾，`Home::~Home()` 不再等待登录线程。系统浏览器打开动作从后台线程改为排队交给界面线程，避免与「界面线程等待登录线程」形成互相等待。`MicrosoftAuth::resetCancellation()` 在启动后台线程前清除旧状态，因此在工作线程真正开始前点击「取消登录」也会生效；取消后不再发出后续请求。

### 测试（全部通过）

新增 `tests/tst_auth.cpp` 与 `tests/auth.pro`（不链接 Qt Network）：授权码 + PKCE 成功链（核对微软令牌、Xbox Live、XSTS、Minecraft 登录、资格、档案六个官方请求的顺序与地址）、设备码轮询（先 `authorization_pending` 再成功）、取消（浏览器拒绝、回调取消、等待期间从另一线程取消、后台线程开始前取消）、网络失败后重试成功、资格为空、档案缺失、无 Xbox 档案、浏览器打开失败、无效响应、缺接入配置不发请求、请求只发往官方主机且凭据不出现在 URL、跨主机/降级/非 GET 重定向不跟随、设备码验证地址非官方时拒绝显示、失败说明脱敏等。

`tests/tst_home.cpp` 用隔离的伪造官方响应与虚构凭据驱动真实窗口控件：登录成功后账号下拉框出现「Alex（微软账号）」并自动选中，启动假 Java 捕获到 `--username Alex`、`--uuid 0123456789abcdef0123456789abcdef`、`--accessToken fake-minecraft-access-token`、`--userType msa`、`--xuid fake-xuid`、`--clientId fake-client-id`；失败说明进入脱敏诊断且「复制诊断」不含虚构凭据；失败后保持离线账号 Alice 并可重试成功；手动改选离线账号后回到离线 `--uuid` 与占位令牌；取消与关闭窗口期间后台登录安全退出；缺接入配置不发出请求；设备码回退时界面显示完整代码并打开微软验证地址。

命令（工作区内全部重编）：`qmake6 -o build/<套件>/Makefile tests/<套件>.pro && make -s -C build/<套件> -j2 && ./build/<套件>/<目标> -silent`（界面套件加 `QT_QPA_PLATFORM=offscreen`）。结果：13 套共 229 项全绿——readiness 30、catalog 11、launch 11、download 29、java 13、install 21、zip 11、accounts 8、auth 24、window 13、instances 11、import 13、ui 34；应用与 `launcher-cli` 均编译通过。`scripts/check.sh` 已加入 `auth` 套件，README 已补充微软账号登录与第十三套测试说明。已合并 `spec/qt-launcher@74697c8`（工单 08 自动换源）：README 说明与 `tests/tst_home.cpp` 两边用例都保留，合并后重新构建并重跑全部套件仍全绿。

### 未完成 / 未验证

- **未做真实联测**：本机没有项目自己的微软应用接入资格（Client ID 与 Minecraft 应用白名单），因此没有向微软或 Minecraft 官方服务发出过一次真实登录请求；工单第 1 条「验证成功后…启动已就绪实例」目前只由可控官方响应验证，真实登录、真实游戏资格与真实令牌启动留给工单 35。
- 真实系统浏览器 + 真实环回回调/设备码页面未做过端到端验证；设备码 `verification_uri` 目前按微软 HTTPS 官方域名校验，真实注册返回的域名需在工单 35 复核。
- 在线身份只保留在本次会话，未实现刷新令牌持久化与重启恢复在线登录（避免在没有接入资格时设计令牌落盘）；该行为已写入 README。
- 本工单的测试数据全部是虚构凭据与可控官方响应，不包含任何真实登录、真实令牌或真实资格结果；工单 35 的真实资格实测保持单列，不与本工单的模拟证据混用。
- 实机验证仅 Linux AMD64 / Qt 6.12.1，界面测试使用 offscreen 平台；跨平台与真实桌面浏览器交互未验证。
