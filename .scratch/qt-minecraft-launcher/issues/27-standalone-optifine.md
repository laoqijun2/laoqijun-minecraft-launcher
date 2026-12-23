# 27: 独立安装 OptiFine

**What to build:** 玩家为兼容的原版游戏选择独立 OptiFine。允许自动获取时一次完成安装，需要手动取得时可从官网获取后接续原清单。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 19、22、23、24 · B05、B06

- [x] 清单标明对应的游戏、OptiFine 版本、Java 和待下载量。独立安装不要求另选模组加载器。
- [x] 从允许且可用的来源自动取得并检查安装包。无法自动获取时，引导玩家前往官网并选择本地包，保留已完成步骤与选项。
- [x] 选错版本或文件损坏时可重新选择，原实例不变。启动器不随包分发未经许可的 OptiFine 安装包。
- [x] 通过统一入口验证自动取得、手动接续和错误文件。对兼容样例实际进入游戏并记录 OptiFine 生效证据。

## Comments

### 2026-12-22 — 实现与验证

实现位于 `src/optifinemeta.*`（官方下载列表解析与缓存）与 `src/optifineinstall.*`（安装包检查、清单、隔离安装与发布、启动前检查），`tools/launcher-cli.cpp` 增加 `--install-optifine` 入口；界面接入留给工单 28。`src/zip.*` 增加只读单条目与列目录接口用于安装包检查。

- **自动获取**：默认不登记任何来源；OptiFine 官方下载页的广告跳转和 `adloadx` 地址不被接受。只有调用方登记了发布方许可的 HTTPS 直链、官方文件名、SHA1 与大小后才自动下载；下载后与运行安装器前都核对类型、内嵌版本与校验值。可用来源由 `OptiFineAutoSource` 描述，受控夹具覆盖成功、缓存复用、垃圾内容、错误构建、SHA1 不符与大小不符。
- **手动接续**：清单给出精确官网地址 `https://optifine.net/downloads` 与期望文件名，确认过的游戏、OptiFine 版本、Java 与目标目录保留在 `OptiFineInstallPlan` 中，随后用同一 `installOptiFine` 入口接续本地包。
- **安装与回退**：只读检查官方 JAR 的清单、安装器类、内嵌版本（`notch/net/optifine/Config.class` 等）、launchwrapper 与 `patch/`；把原始安装包复制到任务管理的隔离目录，用官方包自带的 `optifine.Installer` 无界面安装，核对版本描述、复制的客户端、OptiFine 库与 launchwrapper 后才发布 4 个产物。共享库内容不同时写入前停止；发布失败恢复旧版本目录；`.promoting` 标记与启动前检查识别未完成安装。原版、其他版本与实例存档/配置/模组不变。
- **仓库不含上游文件**：安装包只保存在已忽略的 `build/` 下；测试夹具是按真实目录结构生成的合成 JAR 与官方下载页摘录。
- **证据**：`docs/evidence/27-optifine.md`。Linux AMD64 上复用只读的 1.20.1 与 Java 17，用官方 `OptiFine_1.20.1_HD_U_I6.jar`（SHA1 `227914ab1037762eae44a2e66a568b87d7a02365`）走手动接续完成安装；`--verify` 通过；`--launch` 进入主菜单与 Video Settings，界面显示 `OptiFine HD I6 Ultra`，日志有 `OptiFineTweaker`/`OptiFine ClassTransformer` 与 `OptiFine ZIP file`。自动获取的真实许可来源未做（没有登记来源），只以可控夹具验证。
- **测试**：`tst_optifine` 22 项，经同一公开入口覆盖目录、安装包检查、清单、自动/手动分支、错误文件重选、安装器失败与回滚、启动前检查；`scripts/check.sh` 已加入 `optifine` 套件。
- **未验证**：1.12.2 及更早的旧参数格式安装后启动（目前明确拒绝）；Windows/macOS；1.20.1 以外的真实组合；Forge/Fabric 组合与界面（工单 28）。
