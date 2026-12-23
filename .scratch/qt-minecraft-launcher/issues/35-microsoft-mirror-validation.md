# 35: 正式微软账号与镜像联测

**What to build:** 使用项目获准的接入资格和有游戏资格的测试账号，验证通过系统浏览器登录并启动由镜像参与安装的游戏。确保切换下载源不会泄露玩家身份凭据。

**Blocked by:** 08, 16

**Status:** ready-for-agent

**规格关联** 用户故事 40、41、42、52 · C01

- [x] 记录项目自身正式接入资格是否就绪。需要授权时由账号持有人在系统浏览器完成，不在工单或测试记录中收集密钥和登录凭据。
- [ ] 在具备正式资格时完成真实微软登录、游戏资格确认、BMCLAPI 参与的文件下载及实际启动，核实进入可交互界面的账号与玩家选择一致。
- [x] 用可控响应和虚构凭据覆盖镜像切换、登录失败、重试与手动换号。核对下载目的地、日志和可复制诊断信息，确认认证数据只发给相应官方服务。
- [x] 实测记录仅保留脱敏证据。缺少正式接入资格或测试账号时明确标出未完成的真实验证，模拟成功不能代替联测通过。其他工单无需等待这项外部条件。

## Comments

### 实现与受控联合回归（2026-12-22，Linux AMD64 / Qt 6.12.1）

- 新增应用接缝联合回归 `tests/tst_mirror_auth.cpp` + `tests/mirror_auth.pro`（目标 `tst_mirror_auth`，入口为首页 `Home` 与 Qt 界面共用同一套应用接口）。套件不链接 Qt Network；认证响应、浏览器回调与官方源/BMCLAPI 取数下载全部为可控注入，凭据为虚构值，不联网。
- 覆盖三个场景：
  1. 登录成功（资格与档案确认）后首选 BMCLAPI 安装：镜像客户端内容损坏→仅该文件换官方源；镜像资源对象超时→换官方源；依赖库来自 BMCLAPI；窗口显示首选/实际来源与换源；损坏内容不发布；安装后以在线身份启动并核对参数与日志/诊断/标准输出脱敏。
  2. 资格未确认、网络失败后保持离线账号，重试成功；可复制诊断脱敏；随后手动改选离线账号启动，不混用在线令牌；在线身份不落盘。
  3. 显式锁定「仅官方源」时官方依赖库损坏：安装暂停并列出文件与恢复选择，**未授权前零 BMCLAPI 请求**；仅为该文件临时换源后镜像请求恰好一次、其余文件复用、锁定设置保持不变；在线身份启动且日志/输出/提示脱敏。
- 核对范围：每个认证请求主机属于 `msauth::officialHosts()`；下载/版本元数据地址无 userinfo/查询参数、不含虚构凭据、不发往认证主机；`DownloadFetch`/`DownloadRequestPlan` 无凭据字段。窗口提示、详情窗口、剪贴板诊断、应用数据目录全部文件（含 `launcher-*.log`）与进程标准输出/错误均扫描虚构凭据；游戏日志出现 `[已隐藏]` 脱敏占位。
- 合并工单 10 候选 `1dfb9e1fa957fe469ecab809d087b32639b1954a`（含 09 `06c716a2`）以使用类型化 `DownloadFetch` 与锁定来源策略；解决与 Fabric/Quilt/Forge loader 的冲突并保留双方测试传输（假取数/假下载）与现有行为。`scripts/check.sh` 已加入 `mirror_auth` 套件。
- 合并集成后复验：依次合并 `spec/qt-launcher` tip `43fcc129d9668c4a80cb826c4140dc1f471f911c`（13/14/17/20/21/22）与 `60961e597328ea1ff9b2df6071a7b8cddd3ca090`（09/10 的加载器来源策略接线与 27 独立 OptiFine）。解决 README、spec-status、catalog/install 接口与测试夹具冲突，保留集成方的 `previewVersion` 参数顺序、加载器来源策略（`policyLoaderFetch`、`LoaderInstallContext` 的 `DownloadSourcePolicy`/`DownloadOptions`）与双方注入传输（假取数/假下载，不联网）。
- 定向验证（`-j1`，最终合并后逐个套件构建运行）：`tst_mirror_auth` 3 场景全绿（QtTest Totals: 5 passed, 0 failed，含 init/cleanup）；21 个套件合计 457 通过 / 1 跳过、0 失败——readiness 37、gameruntime 21、catalog 15、launch 23、download 45、java 22、install 37、zip 11、accounts 8、auth 24、window 13、instances 14、import 13、importzip 16（1 项真实材料用例默认跳过）、layers 8、quilt 22、fabric 22、forge 24、optifine 22、ui 55、mirror_auth 5（3 个场景 + init/cleanup）；应用与 `launcher-cli` 均编译通过。
- 证据与可复现联测计划：[`docs/evidence/35-microsoft-mirror-validation.md`](../../../docs/evidence/35-microsoft-mirror-validation.md)。

### 正式接入资格检查（只报告布尔值，未读取或记录任何值）

`./scripts/check-microsoft-registration.sh` 输出：

```
project_microsoft_registration_check:
LAUNCHER_MS_CLIENT_ID=absent
LAUNCHER_MS_TENANT=absent
owner_authorized_test_account=unverified
```

项目自己的微软应用接入配置未在本机提供，Minecraft 应用白名单登记无法确认；没有账号持有人提供或授权拥有游戏资格的测试账号。本次**没有发出任何真实登录请求**，没有借用第三方 Client ID，也没有绕过接入控制。

### 未完成 / 外部阻塞

- **真实联测未做，工单第 2 项保持未勾选**：缺少项目自己的微软应用接入资格（Client ID 与 Minecraft 应用白名单登记）和账号持有人授权的测试账号，无法完成真实系统浏览器登录、真实游戏资格确认、真实 BMCLAPI 参与下载与实际启动/进入可交互界面后的身份一致性核对。模拟成功不代替联测通过；工单保持开放，外部条件满足后按证据文档第 5 节由账号持有人执行。
- 跨平台真实浏览器/桌面、设备码真实页面、真实网络下的镜像限流与覆盖范围未验证；本次未重复制造真实 429 或全量下载。
