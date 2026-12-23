# 工单 35：正式微软账号与镜像联测

2026-12-22，Linux AMD64（x86_64），Qt 6.12.1。本文把**可控响应下的联合回归**与**项目正式接入资格下的真实联测**分开记录：前者已完成并通过；后者因本机没有项目自己的接入资格与账号持有人授权的测试账号而**仍然开放**，不能由模拟成功代替。

## 结论

| 项目 | 状态 |
| --- | --- |
| 记录项目自身正式接入资格是否就绪 | 已记录：**未就绪**（见下） |
| 正式接入资格下的真实微软登录、资格确认、真实 BMCLAPI 参与下载与实际启动 | **未完成，外部阻塞** |
| 可控官方响应与虚构凭据的登录/镜像联合回归 | 完成：`tst_mirror_auth` 3 个场景全绿，另跑相关套件全部通过 |
| 脱敏范围（窗口提示、可复制诊断、日志文件、标准输出/错误） | 已由联合回归核对，无虚构凭据泄露 |
| 认证数据只发往官方服务、镜像/下载请求不含身份凭据 | 已由联合回归核对 |
| 锁定来源的显式隔离（未授权前不请求镜像，授权仅限该文件） | 已由联合回归核对 |

## 1. 项目正式接入资格检查（只报告布尔值）

启动器的接入配置只来自项目自己的应用注册（环境变量 `LAUNCHER_MS_CLIENT_ID` 与可选的 `LAUNCHER_MS_TENANT`），源码不内置任何第三方 Client ID。检查脚本只输出是否提供，不读取、不打印、不询问变量值：

```
$ ./scripts/check-microsoft-registration.sh
project_microsoft_registration_check:
LAUNCHER_MS_CLIENT_ID=absent
LAUNCHER_MS_TENANT=absent
owner_authorized_test_account=unverified
```

- 本机**没有**项目自己的微软应用 Client ID，也没有可确认的 Minecraft 应用白名单登记。
- 本会话没有账号持有人提供或授权用于联测的、拥有 Minecraft Java 版游戏资格的测试账号（`owner_authorized_test_account=unverified` 表示无法自动证实；没有任何持有人确认）。
- 因此本次**没有向微软、Xbox Live 或 Minecraft 官方服务发出过任何真实登录请求**，也没有借用第三方 Client ID、绕过接入控制或以离线身份冒充在线身份。
- `tst_mirror_auth`、`tst_auth` 等测试工程不链接 Qt Network，注入的取数/浏览器/回调接缝全部是可控假实现；它们不可能发起真实登录。

## 2. 可控官方响应与虚构凭据的联合回归

新增应用接缝回归套件 `tests/tst_mirror_auth.cpp`（`tests/mirror_auth.pro`，入口为首页 `Home`，与 Qt 界面共用同一套应用接口）。所有官方响应录制在测试内，令牌、授权码与玩家名均为虚构值；下载地址与镜像地址按 `download.cpp` 的 `sourceUrl()` 规则生成。测试同时记录认证、版本元数据、文件下载三类接缝收到的每一个 URL，并扫描窗口提示、详情窗口、剪贴板诊断、应用数据目录（账号/实例/日志/来源设置）以及标准输出/错误。

命令（干净构建目录，`-j1` 定向构建与运行）：

```
qmake6 -o build/mirror_auth/Makefile tests/mirror_auth.pro
make -s -C build/mirror_auth -j1
QT_QPA_PLATFORM=offscreen ./build/mirror_auth/tst_mirror_auth -silent
# Totals: 5 passed, 0 failed, 0 skipped, 0 blacklisted（3 个场景 + QtTest init/cleanup）
```

三个场景：

1. **`mirrorFallbackCorruptFileAndOnlineLaunch`**：可控授权码 + PKCE 官方响应确认 Xbox 档案、游戏资格与玩家档案后，以首选 BMCLAPI 安装 1.20.1。
   - 镜像返回的客户端内容损坏：校验失败后只为该文件换到官方源；镜像资源对象超时：换到官方源；依赖库实际来自 BMCLAPI，官方依赖库地址没有被请求。
   - 安装窗口显示「首选 BMCLAPI」「官方源」「BMCLAPI」「换源」；落盘内容与清单一致；损坏内容没有出现在任何目标文件或目录中。
   - 安装后首页自动检查并准备实例，以已确认的在线身份启动：假 Java 收到 `--username`、`--uuid`、`--accessToken`、`--userType msa`、`--xuid`、`--clientId`，账号选择器显示「Alex（微软账号）」。
   - 认证请求全部只发往 `msauth::officialHosts()`；下载与版本元数据请求只到官方源/BMCLAPI（以及版本浏览器读取的 Fabric/Quilt 官方元数据主机），URL 无 userinfo、无查询参数、不含任何虚构凭据。下载接缝只接收 URL 与续传状态，`DownloadRequestPlan` 也只有 User-Agent 与 Range，没有身份凭据字段。
   - 游戏日志文件把凭据行替换为 `[已隐藏]`；启动前失败时，可复制诊断与详情窗口保留原因、恢复建议与脱敏日志，标准输出/错误、窗口提示、应用数据目录均不含虚构凭据。

2. **`failedSignInRetryAndManualSwitchStaySanitized`**：账号验证与失败恢复。
   - 第一次登录资格未确认（官方 `mcstore` 返回空列表）→ 失败并说明原因，保留原离线账号 Alice；第二次网络失败 → 仍保留 Alice；重试成功后才选中在线身份。失败说明与恢复建议进入可复制诊断，但不含任何令牌、授权码；整个过程没有发起文件/镜像请求。
   - 手动改选离线账号后启动：假 Java 收到离线 UUID、占位访问令牌 `0`、`--userType legacy`，没有混入在线令牌。
   - 在线身份只属于本次会话；重启窗口恢复离线账号 Alice；应用数据目录中没有虚构凭据。

3. **`lockedSourcePausesCorruptFileUntilSingleFileSwitch`**：显式锁定隔离。
   - 下载源锁定为「仅官方源」后，官方依赖库内容损坏。安装在校验失败后暂停：窗口列出暂停文件、原因与「本地补件/仅为该文件临时换源」选择；损坏内容没有发布。
   - **未授权前没有任何 BMCLAPI 请求**（包括版本清单、版本描述、资源索引与所有文件地址）；认证请求仍只到官方认证主机。
   - 玩家仅为该依赖库授权临时换源后，只多出这一个 BMCLAPI 文件请求，其余文件复用；安装完成、来源摘要说明「锁定 仅官方源」与 BMCLAPI 换源，`source.json` 仍为「仅官方源」，窗口下载源选择也未改变。
   - 完成后在线身份启动成功；日志、标准输出与窗口提示均脱敏，下载/元数据地址不含凭据。

- **合并集成后的复验**：先合并工单 10 候选 `1dfb9e1fa957fe469ecab809d087b32639b1954a`（含 09 `06c716a2`），再合并 `spec/qt-launcher` 集成 tip `43fcc129d9668c4a80cb826c4140dc1f471f911c`（含 13、14、17、20、21、22），最后合并 `60961e597328ea1ff9b2df6071a7b8cddd3ca090`（含 09/10 的加载器来源策略接线与 27 独立 OptiFine）。最终合并后以 `-j1` 逐个套件构建并运行，21 个套件全部通过：readiness 37、gameruntime 21、catalog 15、launch 23、download 45、java 22、install 37、zip 11、accounts 8、auth 24、window 13、instances 14、import 13、importzip 16（1 项真实材料用例默认跳过）、layers 8、quilt 22、fabric 22、forge 24、optifine 22、ui 55、mirror_auth 5（3 个场景 + init/cleanup），合计 457 通过 / 1 跳过、0 失败；应用与 `launcher-cli` 均编译通过。合并时按 09/10 的类型化 `DownloadFetch` 更新了 `tst_importzip` 与 `tst_forge` 的注入传输，按 17 的现代运行信号（方块图集行）更新了本套件假 Java 的成功启动输出，并按集成的 `previewVersion` 参数顺序更新调用点；所有注入仍是可控测试传输，不联网。

## 3. 认证数据去向与脱敏核对方式

- **目的地**：所有 `AuthHttp` 请求（授权码换令牌、Xbox Live、XSTS、Minecraft 登录、资格、档案）逐个核对主机属于 `msauth::officialHosts()`；下载/元数据请求不含这些主机，认证请求不含 BMCLAPI 或 Mojang 文件主机。重定向安全规则与设备码验证地址校验由 `tst_auth` 覆盖。
- **下载/镜像**：`DownloadFetch` 的参数与 `DownloadRequestPlan` 的结构都没有身份凭据；测试记录的全部地址均无 userinfo/query、无虚构令牌/授权码；真实下载请求只由 User-Agent 与 Range 组成（`tst_download` 的凭据与带凭据地址拒绝用例）。
- **脱敏范围**：`tst_mirror_auth` 在登录、安装、启动、启动前失败期间捕获标准输出/错误，点击「复制诊断」读取剪贴板，打开详情窗口读取展示文本，遍历首页标签文本，并遍历隔离 `HOME`/`XDG_DATA_HOME` 下全部文件（含 `launcher-*.log`）；断言不含虚构令牌与授权码，且游戏日志中出现 `[已隐藏]` 脱敏占位。

## 4. 真实联测仍缺的条件（外部阻塞）

要在项目自有接入资格下完成工单第 2 项，需要同时满足：

1. 项目自己在微软注册的应用接入配置（Client ID；如需租户则连带 tenant），且该应用已按 Mojang 的 Minecraft 游戏服务接入说明登记在 Minecraft 应用白名单中——本次检查为 **absent / 未确认**；
2. 由账号持有人授权、拥有 Minecraft Java 版游戏资格的测试账号——本次 **没有** 持有人提供或确认；
3. 可交互的真实桌面会话与真实系统浏览器，用于完成授权码回调/设备码页面；
4. 真实 BMCLAPI 参与的文件下载与真实游戏启动，并核实进入可交互界面时使用的账号与玩家选择一致。

以上条件在本次会话中均不具备，故真实登录、真实资格确认、真实下载与实际启动**未执行**；工单保持开放。任何受控响应下的成功均不记为正式联测通过。

## 5. 可复现的项目自有浏览器/账号联测计划（由账号持有人执行）

前提：账号持有人使用**项目自己**注册并获批的微软应用与测试账号，不借用第三方 Client ID，不绕过接入控制；不要把 Client ID、tenant、令牌、授权码、Cookie 或带凭据的抓包写入工单、提交或截图。

1. **准备（账号持有人）**：注册项目应用；按 Mojang 说明把应用登记到 Minecraft 应用白名单；准备一个已购买 Minecraft Java 版的测试账号。只在执行联测的终端会话中通过环境变量提供 `LAUNCHER_MS_CLIENT_ID`（必要时 `LAUNCHER_MS_TENANT`），不要写进仓库。
2. **确认布尔状态**：`./scripts/check-microsoft-registration.sh` 应显示 `LAUNCHER_MS_CLIENT_ID=provided`；同时由持有人确认白名单登记与测试账号授权（脚本只能报告环境变量是否提供）。未满足时停止，不进行真实登录。
3. **构建**：在干净目录构建应用与命令行工具（`qmake6 -o build/app/Makefile launcher.pro CONFIG+=release && make -s -C build/app -j1`；或 `./scripts/check.sh` 前先跑定向构建）。
4. **隔离运行**：把 `HOME`/`XDG_DATA_HOME` 指向新的临时目录，保留真实桌面显示；从该会话启动 `./build/app/local-launcher`。不要使用日常游戏存档目录。
5. **真实登录**：点击「登录微软账号」，由账号持有人在系统浏览器完成微软登录与授权（授权码在本机环回回调；若无法监听则使用界面显示的设备码与微软验证页）。核对：成功后账号选择器出现「<玩家名>（微软账号）」，页面说明资格已由 Minecraft 官方服务确认；失败时说明原因、原离线选择保持不变，可重试或手动改选。
6. **镜像参与安装**：在首页「下载源」选择自动（首选 BMCLAPI）或仅 BMCLAPI（真实联测 BMCLAPI 参与），安装 1.20.1；核对安装窗口的来源显示包含 BMCLAPI 与实际来源摘要，资源、依赖库等公开文件来自镜像或按规则换源。必要时在另一个隔离目录用锁定来源验证缺项暂停与临时换源。
7. **启动与身份核对**：安装完成后启动游戏，确认进入主菜单可交互；核对启动参数/游戏日志中的 `Setting user:` 与所选微软玩家名一致（记录时脱敏或仅记录一致性结论，不记录令牌）。不得用离线身份代替在线身份；可用另一隔离测试重试/手动换号验证不会混用。
8. **目的地址核对**：如需网络证据，由账号持有人在本机自行抓包（例如只读代理或系统抓包），核对认证请求只到 `login.microsoftonline.com`、`user.auth.xboxlive.com`、`xsts.auth.xboxlive.com`、`api.minecraftservices.com`，以及 BMCLAPI/文件下载请求不含 `Authorization`、Cookie、令牌或授权码。**不要**把含凭据的原始抓包、HAR 或日志提交；只保留经删去 Authorization/请求体/查询参数后的摘要与结论。
9. **记录**：在工单 Comments 与本文追加：日期、系统与架构、Qt 版本、提交 SHA、桌面/浏览器环境、注册检查布尔输出、登录与重试/换号结果、安装实际来源、启动进入主菜单的脱敏截图、身份一致性结论、失败时脱敏诊断；明确未验证项。真实联测完成前，工单第 2 项保持未勾选。

## 6. 边界与未验证项

- 本次只验证 Linux AMD64 / Qt 6.12.1 / offscreen 下的应用行为；Windows、macOS、Wayland 原生窗口与真实系统浏览器交互未验证。
- 设备码真实页面、真实环回回调端口监听与真实重定向页面未端到端验证（逻辑由 `tst_auth` 的可控响应覆盖）。
- 真实 BMCLAPI 在登录与联测时段的可达性、限流与镜像覆盖范围以实际探测为准；本次没有为了联测重复制造真实 429 或全量下载。
- 真实游戏进入可交互界面后的账号身份核对仍需按第 5 节由账号持有人执行；模拟环境中的假 Java 只验证启动参数与身份选择，不证明真实游戏已进入界面。
