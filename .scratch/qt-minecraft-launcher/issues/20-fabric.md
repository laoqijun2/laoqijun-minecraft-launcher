# 20: 安装 Fabric

**What to build:** 玩家选择受支持的游戏版本和 Fabric Loader，预览兼容组合，确认一次后进入启用 Fabric 的游戏。

**Blocked by:** 06

**Status:** ready-for-agent

**规格关联** 用户故事 15、23、24 · A01、B03

- [x] 清单区分 Fabric Loader 与 Fabric API，显示适用的加载器版本、Java 和待下载项。没有兼容发行版时说明原因。
- [x] 在没有预装 Java 的样例中确认一次即可准备原版、匹配的 Java 和 Fabric，原有实例不受影响。
- [x] 从统一入口重放兼容、不支持及下载失败后恢复场景。失败时不将原版启动误报为 Fabric 安装成功。
- [x] 用兼容的实际游戏版本进入可交互界面，核实 Fabric Loader 的版本及生效证据，记录平台与运行架构。

## Comments

- 2026-12-22 impl-20：Fabric 纵向路径完成，分支 `ticket-20`（基于 `spec/qt-launcher`）。提交：`c88864e` 分层版本解析基础；`8b0b945` 拒绝空/越界声明 id；`89fb41b` Fabric 安装与预览/确认/实例/启动；`376dd8c` 合入集成分支（保留 1d7f8b8 layers 套件与 c9078dc id 校验）；`aa5b1a3` Forge/NeoForge patched 客户端不进 classpath + 导出 `loaderMavenArtifact`/通用分层安装；最终证据提交 SHA 见本轮报告。
- 自动化：`./scripts/check.sh` 走到的 16 个套件全部通过，315 项；其中 `tst_fabric` 22 项覆盖官方 Fabric Meta/Maven 夹具的发行版取数/缓存回落/无适用版本与取数失败说明、清单区分 Fabric Loader 与 Fabric API、真实 profile 依赖库与未声明大小、原版复用与第二次安装零下载、加载器下载失败不标成功、就绪/启动主类与类路径、原版与 Fabric 实例隔离；`tst_layers` 8 项覆盖继承合并、缺失父版本/循环/空 id、就绪证据、加载器库缺失时启动失败、Forge BootstrapLauncher 不把原版 jar 放进 classpath；`tst_home` 新增加载器下拉框/预览/确认清单与取消不写文件的界面流程；`tst_install` 新增相对 `--reuse-root` 链接回归。
- 真实验证（本机 Linux AMD64 x86_64，Java 17.0.21.1，Minecraft 1.20.1，Fabric Loader 0.20.1，离线 Steve，854×480）：
  - 安装：官方 `meta.fabricmc.net`/`maven.fabricmc.net`，在已复用的原版安装上追加 9 个文件（8 个加载器依赖库 + 加载器描述）/ 4.3 MB / 14.9 s，原版 3632 个文件全部复用；总计 3641 文件 / 706.2 MB；`fabric-loader-0.20.1-1.20.1` 版本目录通过 `--verify`（输出「安装包含 Fabric Loader 0.20.1」）。
  - 启动：Xvfb 1280×720 + llvmpipe，40.4 s 取得运行信号；日志 `Loading Minecraft 1.20.1 with Fabric Loader 0.20.1`、`Loading 4 mods: fabricloader 0.20.1 (mixinextras 0.5.5), java 17, minecraft 1.20.1`、`Setting user: Steve`、`Reloading ResourceManager: vanilla`；主菜单截图 `docs/evidence/minecraft-1-20-1-fabric-main-menu.png`。桌面路径同一实例也取得运行信号（44.3 s），未截图。
- 失败路径：加载器依赖下载失败时结果 `ok=false`，错误说明「原版游戏文件已安装，但 Fabric Loader 未就绪」，不写加载器版本描述，`versionDirectory` 不指向加载器层；恢复后重试只补加载器文件并成功。上游无适用构建时预览给出原因并禁用安装。
- 限制：只验证 Fabric + 1.20.1 + Linux AMD64；Fabric API 不随加载器安装（工单 26）；未装真实模组验证 Fabric API 生效；Xvfb 26.1.0 在停止客户端后可能 SIGSEGV（渲染/截图正常）；其他平台/版本/加载器仍待验证。仓库不含游戏、Java 或加载器二进制；真实产物只在忽略的 `build/fabric-test/`。
