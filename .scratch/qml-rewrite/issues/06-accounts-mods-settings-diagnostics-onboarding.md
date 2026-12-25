# 06: 账号、模组、设置、诊断与引导 QML（批 3）

**What to build:** 把 `Home` 剩余部分（微软/离线账号、模组前置库、下载源/代理/外观/窗口行为/下载档位设置）提取为 `AccountsController`、`ModsController`、`SettingsController`，写成 QML 页面（`AccountsPage`、`SettingsPage`、`ModsPage`）；首次运行引导统一到新外壳/设计；删除 `ModDependencyDialog` 与 `Home` 残余。诊断（检查详情/脱敏复制）已划入 05 的 `InstancesController`/`HomePage`，本工单不做诊断页。

**Status:** ready-for-agent

**Blocked by:** 05（Home 删除与控制器拆分）；01（关闭注册表接入登录/模组任务的取消）。

## 验收条件

- [ ] `AccountsController`：离线账号列表/创建/选择/删除；微软浏览器登录（loopback + PKCE）与设备码登录（用户码、验证地址、到期倒计时、复制/打开、取消）；登录阶段状态与失败原因（脱敏）；自动静默刷新与多账号并存；凭据保护状态（KWallet/QtKeychain 或加密文件）；登出；账号切换通知实例页。登录任务支持取消且可被关闭流程取消（接 01）。
- [ ] `AccountsPage.qml`：玩家身份区（当前账号、账号类型、离线名、微软账号列表）；离线账号创建/选择/删除；微软登录按钮（浏览器/设备码）、设备码面板、取消、刷新、登出、凭据保护说明；错误与成功提示；不泄露任何令牌/凭据（含复制与日志）。
- [ ] `ModsController` + `ModsPage.qml`：选择实例 → 查询 Fabric API 等前置库（Modrinth 官方，核对 SHA1/大小）→ 预览将补齐的模组 → 确认下载到实例 mods 目录；进度/取消/失败恢复；沿用 `ModDependencyApp` 语义与缓存目录；不联网的测试注入保留。
- [ ] `SettingsController` + `SettingsPage.qml`：外观（跟随系统/深色/浅色，写 `setup.json` 并即时生效）；下载源（自动/仅官方/仅 BMCLAPI，写 `source.json`，说明自动测速与锁定语义）；代理（系统/直连/自定义 HTTP/SOCKS5 + 地址端口认证，凭据不回显、不写日志）；下载档位（平衡/低占用/高速 + 可选限速）；窗口行为（保持原样/隐藏后恢复/完全退出，写 `window.json`）；关闭时确认开关；Java 路径；重新运行首次运行引导；设置变更即时通知相关控制器。
- [ ] 设置补充：低占用模式（软件渲染，写 `render.json` 的 `lowFootprint`，默认关，重启生效）；关闭时确认通过 `AppController::setConfirmOnClose` 读写；下载档位/限速存 `download.json`；`reopenOnboarding()` 发 `onboardingRequested()` 由 Main 重开引导。
- [ ] 首次运行引导 `OnboardingWizard.qml` 更新到新设计/控制器：Java → 外观 → 下载源与代理 → 微软登录（可跳过）→ 完成；条件页规则与 `setup.json` 语义不变；登录取消/关闭接入 01；样式与主界面一致。
- [ ] 删除 `src/moddialog.*`、`Home` 残余；`tst_home` 剩余覆盖迁到 `tst_accountscontroller`/`tst_modscontroller`/`tst_settingscontroller`（诊断部分归 05 的 `tst_instancescontroller`）；`tst_mirror_auth`、`tst_isolation` 改为驱动控制器；记录旧→新测试映射。
- [ ] `tests/tst_qmlshell` 覆盖新页面关键状态（账号/设置/诊断/引导）；`qmllint` 通过；`scripts/check.sh` 全绿；真实 KDE 会话：离线账号启动、设置明暗切换、下载源切换、复制诊断脱敏检查、重新运行引导。

## 说明

微软登录与凭据语义见 `src/auth.*`、`src/accounts.*`、`src/credentials.*` 与 ADR-0003、工单 03/16/36；模组见 `src/moddeps.*` 与工单 26；下载源/代理见 `src/downloadsupport*.*` 与工单 08/09/35；诊断见 `src/diagnostics.*` 与工单 17；引导见 `src/onboarding.*` 与工单 05。
