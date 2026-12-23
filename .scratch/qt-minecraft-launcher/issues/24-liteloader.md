# 24: 安装 LiteLoader

**What to build:** 玩家选择支持 LiteLoader 的历史游戏版本，取得匹配的加载器并沿用旧版本所需的启动方式进入游戏。

**Blocked by:** 14

**Status:** ready-for-agent

**规格关联** 用户故事 16、24 · B03

- [x] 依据可核对的历史发行信息给出匹配构建，保留旧版游戏所需的 Java、资源和启动参数。
- [x] 在有可用来源的兼容组合上确认一次后完成安装。若历史来源失效或缺少匹配构建，说明缺项，原实例依然可用。
- [x] 通过统一入口验证兼容版本、无对应构建和下载失败。核对启动时仍使用预览中的游戏版本及加载器。
- [x] 用可取得的兼容版本实际进入游戏并记录 LiteLoader 生效证据。缺少材料时保留待验证状态和准确原因。

## Comments

### 实现（2026-12-22）

- 适配器在 `src/liteloadermeta.cpp`，经共享 `loader.h/.cpp` 分派（`loadLoaderCatalog` / `buildLoaderPlan` / `installLoaderBuild`），不另起安装器或第二套界面。`liteloaderCatalog` 读取发布方 `versions.json`：先请求官方 HTTPS `https://dl.liteloader.com/versions/versions.json` 一次；2026-12-22 该主机 HTTP/HTTPS 与 `redist` 均返回 500，故失败后改用 BMCLAPI 文档映射 `https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json`（302 到 `mirrors.ustc.edu.cn/bmclapi/...`，200，22495 字节同一清单），并在预览/安装说明里写明「官方清单 HTTP 500，改用 BMCLAPI 镜像」；两者都失败才回落 `cache/liteloader/versions.json`，仍失败则说明两个来源原因。全部请求只用 HTTPS，不请求或回落到 HTTP。
- 发行版：按发布方清单列出每个游戏版本的 release 与 SNAPSHOT 构建（1.12.2 只有 `1.12.2-SNAPSHOT`；1.10.2 有稳定的 `1.10.2` 与 `1.10.2-SNAPSHOT`，推荐稳定版；1.7.10 保留 `1.7.10_00`–`04` 五个 release）。`latest` 别名与具体构建内容相同，不重复列出。未收录的版本（如 1.20.1/1.13+）返回「LiteLoader 没有适用于 Minecraft … 的发行版（只支持到 1.12.2）」，保留版本选择并说明原因，原版仍可安装。未指定构建时选最新稳定版；只有快照的版本（1.12.2）选唯一快照构建。
- 启动方式与 Java：LiteLoader 1.5.2–1.12.2 全部为旧格式 `minecraftArguments`。`resolveLiteloaderBuild` 读取原版版本描述（缓存优先，其次按清单 SHA1 校验取数），保留原版 `minecraftArguments` 原文并在末尾追加 `--tweakClass <发布方清单的 tweakClass>`（实测为 `com.mumfrey.liteloader.launch.LiteLoaderTweaker`，来自清单与发布 jar 的 `TweakClass` 头），主类 `net.minecraft.launchwrapper.Launch`，层描述 `versions/liteloader-<构建>/liteloader-<构建>.json` 通过 `inheritsFrom` 指向原版；原版目录、资源索引与依赖不变。Java 要求固定为 8：1.12.2 发布 jar 含 429 个 major 52（Java 8）类、1.10.2 最高 major 50、launchwrapper 1.12 为 major 50；原版 1.12.2/1.10.2 也声明 `jre-legacy` 8。非旧格式（现代 `arguments`）、原版参数已含 `--tweakClass`、缺 launchwrapper 或 tweak 类不是 `com.mumfrey.liteloader.*` 时在写文件前拒绝。
- 依赖与来源：清单里的 launchwrapper、asm-all、jopt-simple 等坐标按已知官方仓库解析为 HTTPS 地址（`libraries.minecraft.net`、Maven Central `repo.maven.apache.org`；清单里声明的 http 地址只接受已知官方主机并升级为 https，未知仓库拒绝）；每个依赖从官方仓库的 `<jar>.sha1` 取 SHA1（失败时回落 BMCLAPI 同路径 `.sha1`），取不到或无效即失败。LiteLoader jar 使用发布方清单声明的 MD5 作为内容标识（下载引擎新增 `md5` 校验：与 SHA1 一样可复用、可换源、失败不发布）；1.12.2 的 `1420785e…` 与发布方 Jenkins 的 `liteloader-1.12.2-SNAPSHOT-release.jar` 逐字节一致，1.10.2/1.9.4/1.8/1.7.10/1.7.2/1.6.4/1.5.2 的 BMCLAPI 镜像产物 MD5 与清单一致。官方 `repo.liteloader.com` 上的 1.10.2/1.9.4 文件已被重建、MD5 与清单不符，不采用。
- 镜像与缺项：`sourceUrl` 把 `dl.liteloader.com`（`/versions/...`、`/repo/...`）、`repo.liteloader.com` 与 `repo.maven.apache.org/maven2/...` 映射到 BMCLAPI `/maven/...`；`sourceProvidesCategory` 对 LiteLoader 加载器/依赖类别返回 BMCLAPI 可用。最新构建的 jar 在镜像有发布文件（如 1.12.2-SNAPSHOT、1.10.2、1.7.10 的别名路径）；更早的历史构建与已有稳定版的 SNAPSHOT 镜像返回 404，仍列出但安装下载时按缺项报告（不清空已校验的原版文件、不写层、不标成功）。自动模式官方失败后只为 jar 换到 BMCLAPI（`switched=1`），实际来源显示在安装结果。
- 界面与 CLI：版本浏览器加载器下拉框增加 LiteLoader 构建（`liteloader|构建`），状态行与确认清单说明 launchwrapper/Java 8 与 `.litemod` 模组不随加载器安装；预览失败禁用安装。`launcher-cli --loader liteloader[:构建]` 复用同一解析与 `installVersion`，帮助文本已更新；`versionmeta::detectLoader` 识别 `com.mumfrey:liteloader`，就绪报告与启动使用 `LiteLoader <构建>` 证据。
- 共享接缝：`DownloadItem` 增加 `md5`、`fileMatches(..., md5)` 可选参数、`publishPart`/`fetchItem`/`downloadFiles` 的 MD5 校验与内容标识判断；`install.cpp` 对加载器说明去重（清单说明与加载器说明相同项不再重复显示，Quilt/Fabric/Forge 同样受益）；`tests/liteloader.pro` 与 `scripts/check.sh` 接入；`README.md`、`docs/evidence/24-liteloader.md` 更新。

### 测试

- `tests/tst_liteloader.cpp`（17 项）配 `tests/fixtures/liteloader/`（发布方清单原文 22495 B、Mojang 1.12.2/1.10.2 版本描述原文、官方 `.sha1` 录制值；不提交 jar）：发行版排序/推荐/历史构建、1.12.2 仅快照、1.10.2 稳定+快照、官方 500→镜像、双源失败、缓存回落、未收录版本；真实 1.12.2/1.10.2 元数据的层内容（主类、`minecraftArguments` + tweak、3 库、时间/类型）、jar 路径/MD5/URL、依赖 SHA1 与官方地址、未声明大小；未知构建、缺 launchwrapper、非法 tweak、缺 `.sha1`、非旧格式、重复 `--tweakClass` 被拒；`sourceUrl`/`downloadTargets`/来源类别；安装（9 文件 = 原版 5 + 2 依赖 + jar + 层，来源「官方源 5、BMCLAPI 1、复用 2、1 个换源」，第二次全复用）、镜像失败保留原版且不标成功、重试补缺、MD5 不符拒绝；层继承与识别、就绪报告与缺 jar 失败、启动主类/类路径/`--tweakClass`/`--version`；预览分类与说明、现代版本无发行版。
- `tests/tst_download.cpp` 新增 2 项（31 项）：MD5 可作内容标识换源、MD5 不符拒绝；MD5 相符文件零网络复用、篡改后重下。
- `tests/tst_home.cpp` 新增 2 项（合并后套件共 53 项）：真实版本浏览器选择 1.12.2 + LiteLoader，预览/确认写明 launchwrapper、Java 8、`.litemod` 边界，取消不写文件；1.20.1 没有 LiteLoader 发行版的说明与原版仍可安装。
- 相关回归：`tst_catalog` 12、`tst_install` 29、`tst_layers` 8、`tst_fabric` 22、`tst_quilt` 22 通过；完整 `scripts/check.sh` 结果见下方「提交」与 `docs/spec-status.md`。

### 实机证据（Linux AMD64，2026-12-22）

完整记录见 [docs/evidence/24-liteloader.md](../../../docs/evidence/24-liteloader.md)，截图在 `docs/evidence/minecraft-1-12-2-liteloader-main-menu.png`、`minecraft-1-12-2-liteloader-select-world.png`、`minecraft-1-10-2-liteloader-main-menu.png`、`minecraft-1-10-2-liteloader-select-world.png`。

- 只读复用 `build/worktrees/ticket-14/build/legacy/game` 与 `.../legacy/java/jre-legacy-linux`（1.8.0_202）；目标、缓存、实例、日志在 `build/worktrees/ticket-24/build/liteloader-test/`。
- **1.12.2 + 1.12.2-SNAPSHOT**：1333 文件（下载 4：2 依赖 + 1 jar + 本地层；复用 1329），1.9 MB / 21.0 s；实际来源「官方源 2 个，BMCLAPI 1 个，复用 1329 个，1 个文件已换源」；`--verify` 通过并提示「安装包含 LiteLoader 1.12.2-SNAPSHOT」与旧版参数。Xvfb :90 + llvmpipe：3.7–5 s 运行信号，窗口 `Minecraft 1.12.2` 854×480；日志 `Loading tweak class name com.mumfrey.liteloader.launch.LiteLoaderTweaker`、`Bootstrapping LiteLoader 1.12.2`、`LiteLoader 1.12.2 starting up...`、`LiteLoader begin PREINIT/INIT/POSTINIT`、`Reloading ResourceManager: Default, LiteLoader`；XTEST 点击 Singleplayer（窗口内 427,232）进入 Select World 并截图。
- **1.10.2 + 1.10.2（稳定版，默认选择）**：1138 文件（下载 203 = 官方 201 + BMCLAPI 1 + 本地层 1；复用 935），29.7 MB / 85.4 s；镜像 jar MD5 `8a7c21f3…` 与清单一致；`--verify` 通过。Xvfb :90：4.2 s 运行信号，窗口 `Minecraft 1.10.2`；日志 `Bootstrapping LiteLoader 1.10.2`、`Discovered 0 total mod(s)`、`Reloading ResourceManager: Default, LiteLoader`；XTEST 点击 Singleplayer 进入 Select World 并截图。
- 环境限制：离线身份（Realms 授权失败）、缺 `libflite`（Narrator）、`ALSOFT_DRIVERS=null`；1.12.2 的 JInput 在无 `/dev/input` 的 Xvfb 下抛 `NullPointerException` 被 LiteLoader 捕获，不影响启动；1.10.2 主菜单在 llvmpipe 下约 60 s 后才出现（首次 30 s 截到 Mojang 启动画面）。

### 待验证与边界

- 实机只覆盖 Linux AMD64 + 1.12.2-SNAPSHOT 与 1.10.2 稳定版（Java 8、Xvfb/llvmpipe、无第三方 `.litemod`）。1.9.4、1.8、1.7.10、1.7.2、1.6.4、1.6.2、1.5.2、1.11–1.12.1 只核对清单/镜像哈希或自动化规则，**待验证**。
- 更早历史构建（1.7.10_00–_03、1.10.2-SNAPSHOT、1.9.4-SNAPSHOT 等）在发布方清单可核对，但 2026-12-22 官方主机 500、BMCLAPI 只保存每个游戏版本的最新构建，无可用发布文件，安装按缺项报告；**待发布方恢复或出现可核验来源**。
- 未验证 Windows/macOS/ARM64、Java 17+ 运行旧版；未安装 `.litemod`，LiteLoader 生效由 tweaker/POSTINIT/资源管理器/主菜单点击/启动命令行确认。
- 锁定来源（工单 09）未合入本分支：自动模式官方→BMCLAPI 换源已实测；锁定官方源时官方主机 500 应按 09 缺项路径处理；发行清单取数在官方失败后回落 BMCLAPI 镜像，合并 09 后是否受锁定元数据策略约束需复验。
- 界面中加载器下拉框一次最多显示 25 个构建（1.7.10 的 5 个不会触顶）；无 `.litemod` 依赖解析/自动补齐（模组前置库不在本工单）。

### 交接：锁定来源（09/10）与新版下载接缝

**当前行为（09/10 尚未合入本分支）**

- **发行清单**：`liteloaderCatalog`/`resolveLiteloaderBuild` 先请求官方 `https://dl.liteloader.com/versions/versions.json` 一次；失败后请求 BMCLAPI `https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json`；再失败才读 `cache/liteloader/versions.json`。适配器不读取 `DownloadSource`/09 策略，因为加载器元数据仍共用 `CatalogFetch`。CLI `--source bmclapi` 会把官方清单 URL 经 `sourceUrl` 改写到 BMCLAPI（`/versions/versions.json` 有专门映射），此时不会真正请求官方主机；GUI 默认 Official 会先请求官方再回落镜像。两种情况下都不降级成 HTTP。注意：CLI `--source bmclapi` 下首次请求被改写后成功，说明会写「来自发布方 versions.json」而不是「镜像」，这是 `CatalogFetch` 看不到改写的既有局限。
- **jar 与依赖**：`DownloadItem` 保存官方 URL，下载引擎按来源策略改写/换源。`LiteLoader 加载器`、`LiteLoader 依赖库` 两类 `sourceProvidesCategory(BmclApi)` 为 true。官方 `dl.liteloader.com` 失败（当前 500/超时）→ 自动模式只为该文件换到 BMCLAPI `/maven/com/mumfrey/liteloader/...`；依赖官方源正常，BMCLAPI 的 `/maven/` jar 与 `.sha1` 也已实测可用。LiteLoader jar 只有发布方 MD5：`DownloadItem.md5` 参与校验、复用与 `identityKnown`。
- **依赖 `.sha1`**：先官方（`libraries.minecraft.net`/`repo.maven.apache.org`），失败回落 BMCLAPI `/maven/...sha1`；这两条在适配器内直接走 `CatalogFetch`，不受 09 锁定策略控制。
- **原版版本描述**：先读 `cache.versionFile`，没有才取 `baseVersion.url`（官方 piston-meta；CLI `--source bmclapi` 经 `sourceUrl` 改写）。
- **镜像可用范围**：每个游戏版本只保存最新推荐构建（有 release 则 release，否则 snapshot）：1.12.2-SNAPSHOT、1.10.2、1.9.4、1.8、1.7.10（别名路径）等；1.10.2-SNAPSHOT、1.9.4-SNAPSHOT、1.7.10_00–_03 等不在镜像。历史构建在任何来源都拿不到，会按缺项报告。
- **缓存**：`cache/liteloader/versions.json` 没有发布方哈希可核对（清单本身不声明），与 Fabric/Quilt 一样信任缓存。

**09 合入时建议改的接缝**

1. 元数据锁定：给 `liteloaderCatalog`/`resolveLiteloaderBuild` 传入 `DownloadSourcePolicy`/`DownloadMetadata`，与 Fabric/Quilt/Forge 统一。锁定 Official 时官方清单失败应 gated 而不是回落 BMCLAPI；锁定 BMCLAPI 时应跳过官方请求；玩家授权 metadata 临时换源后才回落；缓存回落也应按锁定语义决定。
2. 依赖 `.sha1` 与 base 版本描述同样走元数据策略：锁定 BMCLAPI 时不要先请求官方 sidecar/版本描述；锁定 Official 时不要用镜像。
3. `DownloadItem.md5`：09 分支里 `fetchItem`/`downloadFiles` 的 `identityKnown = !item.sha1.isEmpty()` 与恢复选项判断必须把 `md5` 计入（否则 LiteLoader jar 锁定时不会提供本地补件/临时换源，`DownloadFileOutcome.identityKnown` 也会错）；本地补件校验需同时接受 MD5（`fileMatches(..., md5)`）。
4. 10 的续传：依赖库有 SHA1 但未声明大小（`size=-1`），按现有规则不续传 `.part`、从头重下；jar 只有 MD5、大小未知，同样不续传。若后续声明大小，`publishPart` 已有 MD5 校验。
5. `sourceProvidesCategory`：保持 `LiteLoader 加载器`/`LiteLoader 依赖库` 对 BMCLAPI 为 true。锁定 Official 时 jar 在官方 dl（当前 500）失败，按 09 暂停/恢复；锁定 BMCLAPI 时最新构建可用、历史构建 404 进入缺项。
6. 界面/CLI：09 的锁定设置与恢复流程需覆盖 `catalogdialog` 的加载器预览/安装（`loaderChoice`、`installVersion` 请求）与 CLI `--lock-source`；LiteLoader 复用同一路径。
7. 下载引擎失败分类：官方 dl 返回 500 被归为 `Unknown`/可重试；锁定 Official 时 09 的暂停文案需能解释「发布方主机 500」而不是 404 缺包。

**测试关注点**

- 现有：`tst_liteloader` 的请求序列（官方→镜像各一次、全部 HTTPS）、缓存回落、`sourceUrl` 映射、`downloadTargets` 顺序、自动换源、MD5 拒绝、失败保留原版、重试只补缺项、预览/就绪/启动参数；`tst_download` 的 MD5 校验/换源/复用；`tst_home` 的 LiteLoader 预览/确认/取消与 1.20.1 无构建说明。
- 09/10 接入后建议新增：锁定 Official/BMCLAPI 下清单、base 版本描述、依赖 sidecar、jar（最新与历史构建）四类请求的目的地；锁定 Official 时 jar 暂停→重试/本地补件（MD5 校验、错误文件拒绝）/仅该文件临时换源，其他文件继续；锁定 BMCLAPI 时官方主机零请求；锁定下缓存回落；恢复后仍为玩家所选构建（1.10.2 稳定 vs 显式快照）；中断/重开时 `.part` 清理与旧文件保护。
- 既有 flaky：`tst_fabric` 的启动参数捕获在并行高负载下偶发读不到假 Java 写入的 args（重跑即过），与本工单改动无关；遇到时重跑确认。

**未经验证的边界**

- 1.5.2–1.9.4、1.11–1.12.1 等历史版本只核对清单/镜像哈希或自动化规则，未实机；1.9.4/1.8/1.7.10 等最新构建 jar 的镜像 MD5 已核对，但未安装启动。
- 未验证 Windows/macOS/ARM64、Java 17+ 运行 LiteLoader、第三方 `.litemod`、LiteLoader 与 Forge/OptiFine 组合、真实桌面窗口语义；1.10.2 在 llvmpipe 下首次进入主菜单约需 60 s（证据脚本等待 62 s），属软件渲染时序，不代表真机表现。

### 提交（ticket-24 分支）

- `f246f2d` LiteLoader 适配器、MD5 下载校验、来源映射、CLI/界面接入与 `tst_liteloader` / `tst_download` / `tst_home` 测试。
- `134bf53` 合入工单 14（旧版启动参数/classifier/资源布局，c434a96）。
- `843e943` 合入集成基线 a87a403（工单 14、Fabric/Quilt、Forge/NeoForge）。
- `2c0a1a0` 实机证据、截图、README/工单/规格状态与加载器说明去重。
- `a4e1330` 合入集成 d6e50dd（OptiFine 27、实验版 ZIP 13、窗口验证 17）。
- `e40d5c6` 把 LiteLoader 适配器链接进 `tst_import` / `tst_importzip`（集成后 loader.cpp 被导入套件引用）。
- 最终完整检查（合并 d6e50dd 后）：`./scripts/check.sh` 通过 21 个套件、439 项（`importzip` 1 项跳过，0 失败）：
  readiness 37 · gameruntime 21 · catalog 12 · launch 22 · download 31 · java 20 · install 29 · zip 11 · accounts 8 · auth 24 · window 13 · instances 14 · import 13 · importzip 16（1 跳过）· layers 8 · quilt 22 · fabric 22 · liteloader 17 · forge 24 · optifine 22 · home 53。
