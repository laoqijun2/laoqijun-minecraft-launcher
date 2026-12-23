# OptiFine 夹具

- `downloads.html`：2026-12-22 从 <https://optifine.net/downloads> 摘录的真实页面片段，只保留
  Minecraft 1.21.11、1.20.2、1.20.1 三节，用于解析测试与缓存回落测试。页面把旧版和预览版放在
  折叠区里，但原始 HTML 已包含全部行。
- 官方安装包本体没有进入仓库。`tst_optifine.cpp` 在测试运行时按真实安装包的目录结构生成
  合成 JAR（清单 `Main-Class: optifine.InstallerFrame`、`optifine/Installer.class`、
  `Patcher`、`OptiFineTweaker`、`notch/net/optifine/Config.class` 内嵌版本标记、
  `launchwrapper-of.txt` 与 `launchwrapper-of-<版本>.jar`、`patch.cfg` 与 `patch/*.xdelta`）。
  这些合成包只包含测试字节，不含任何上游 OptiFine 文件。
- 2026-12-22 观察到的真实 1.20.1 安装包（仅用于核对夹具形状，未入库）：
  - 文件名 `OptiFine_1.20.1_HD_U_I6.jar`，7,145,205 字节，
    SHA1 `227914ab1037762eae44a2e66a568b87d7a02365`。
  - 清单：`Main-Class: optifine.InstallerFrame`、`TweakClass: optifine.OptiFineForgeTweaker`。
  - `notch/net/optifine/Config.class` 含 `OptiFine_1.20.1_HD_U_I6`；
    `launchwrapper-of.txt` 为 `2.3`；`patch/` 下为 `.xdelta` 与 `.md5` 补丁。
  - 官方安装器无命令行目标目录参数，只按 `user.home` / `APPDATA` 定位 `.minecraft`；
    因此无界面安装把隔离的 `user.home`（Windows 同时设 `APPDATA`）指向暂存目录。
