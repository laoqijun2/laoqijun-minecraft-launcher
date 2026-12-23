# 工单 24：LiteLoader 历史安装与实机启动

2026-12-22 在 Linux AMD64（CachyOS，内核 `7.3.9-1-cachyos`，Qt 6.12.1）上，用实际 `launcher-cli`（与界面共用 `installVersion` / `checkLocalGame` / `GameLauncher`）为 Minecraft **1.12.2 快照版（1.12.2-SNAPSHOT）**与 **1.10.2 稳定版（1.10.2）**安装 LiteLoader，校验后在 Xvfb 虚拟显示器上进入主菜单并真实点击主菜单。官方发布主机 `dl.liteloader.com` 本次不可用；发行清单与最新构建由发布方文档列出的 BMCLAPI 镜像提供（见下），没有降级成 HTTP，也没有采用无法核验的归档。

## 验收环境与隔离

- 真实游戏与 Java 只读复用 `build/worktrees/ticket-14/build/legacy/game`（工单 14 已实机验证的 1.12.2 等版本）与 `.../legacy/java/jre-legacy-linux`（Mojang `jre-legacy` 1.8.0_202）。安装目标、缓存、实例与日志都在 `build/worktrees/ticket-24/build/liteloader-test/`（`build/` 已忽略），不写入 `ticket-14` 根目录，也不触碰用户桌面。
- 安装目标里复用的文件是指向 `ticket-14` 原件的只读链接；`--game-root` 为新目录，`--instance` 独立，存档、模组、配置相互隔离。
- Xvfb 使用工单 17 验证过的解包二进制 `build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb`，独立显示 `:90`（`-screen 0 1280x720x24 -nolisten tcp`），Mesa/llvmpipe 软件渲染；不使用 `xauth`，不向用户桌面注入输入。
- 游戏窗口按标题 `Minecraft 1.12.2` / `Minecraft 1.10.2` 用 Xlib 枚举定位；XTEST 只在本脚本创建的 `:90` 上点击窗口内“Singleplayer”按钮；截屏用 `import -window <id>`。
- 离线身份 `Steve`；未安装第三方 `.litemod`；未改动系统 Java、系统目录或用户桌面。

## 上游取数与来源核对（2026-12-22 实测，请求数受限）

| 地址 | 结果 |
| --- | --- |
| `https://www.liteloader.com/` 与 `/download` | HTTP 200；下载表列出 1.12.2 **SNAPSHOT**、1.10.2 **STABLE**、1.9.4 STABLE、1.7.10 STABLE 等；页面把发行清单（`versions.json`）指向 `http://dl.liteloader.com/versions/versions.json`，安装器指向 `dl.liteloader.com/redist/...` 与 `jenkins.liteloader.com` |
| `https://dl.liteloader.com/versions/versions.json`（以及 `http://...`） | **HTTP 500**（1208 字节错误页）；无法取得官方清单 |
| `https://dl.liteloader.com/redist/1.10.2/liteloader-installer-1.10.2-00.jar`（http/https） | **HTTP 500** |
| `https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json` | HTTP 200（302 到 `mirrors.ustc.edu.cn/bmclapi/...`），22495 字节；BMCLAPI 文档列出的映射：`dl.liteloader.com/versions/versions.json` → `/maven/com/mumfrey/liteloader/versions.json` |
| `https://bmclapi2.bangbang93.com/.../1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar` | HTTP 200，1 680 383 字节，MD5 `1420785ecbfed5aff4a586c5c9dd97eb`，SHA1 `d71bcab251d1b36e4827c8f7e7499596a1bd7c62` |
| 发布方 Jenkins `.../LiteLoader 1.12.2/4/.../liteloader-1.12.2-SNAPSHOT-release.jar` | HTTP 200，1 680 383 字节，MD5/SHA1 与上一行**逐字节相同**；`...-SNAPSHOT.jar`（767 725 字节）是另一份开发产物，不作为发布文件 |
| BMCLAPI 镜像其它版本 jar | 1.10.2：1 477 661 B / `8a7c21f32d77ee08b393dd3921ced8eb`；1.9.4：1 404 060 B / `571ad5e6edd5ff40259570c9be588bb5`；1.8：666 286 B / `6e9028816027f53957bd8fcdfabae064`；1.7.10：533 903 B / `63ada46e033d0cb6782bada09ad5ca4e`；1.7.2：279 127 B / `ab554c21f28fbc4ae9b098bcb5f4cceb`；1.6.4：86 442 B / `531c116f71ae2b11033f9a11a0f8e668`；1.5.2：47 065 B / `53639d52340479ccf206a04f5e16606f`；MD5 **全部等于发布方清单**对应构建 |
| `https://repo.liteloader.com/com/mumfrey/liteloader/{1.10.2,1.9.4}/...jar` | 官方 Maven 主机可访问，但文件已被重建：1.10.2 为 743 668 B / MD5 `d9c3f8d09f661d8a881af107ded08abd`，1.9.4 为 760 665 B / MD5 `48818bcd5000a2fe2b7bfe4f6db22803`，**与发布方清单声明的 MD5 不一致**，因此不采用 |
| BMCLAPI 镜像的 `1.10.2-SNAPSHOT`、`1.9.4-SNAPSHOT` 目录 | HTTP 404；镜像每个游戏版本只保存最新构建（1.10.2 为稳定版、1.9.4 为稳定版、1.12.2 为快照版） |
| `bmclapi.../maven/com/mumfrey/liteloader/1.7.10_04/liteloader-1.7.10_04.jar`（更早历史构建路径） | HTTP 404；官方主机 500，历史构建当前无可用来源，安装时按缺项报告 |
| `https://libraries.minecraft.net/net/minecraft/launchwrapper/{1.12,1.11,1.9,1.8,1.5,1.3}/...jar.sha1`、`jopt-simple:4.5` | HTTP 200；1.12 为 `111e7bea9c968cdb3d06ef4632bf7ff0824d0f36`；镜像 `/maven/...jar.sha1` 同值 |
| `https://repo.maven.apache.org/maven2/org/ow2/asm/asm-all/{5.2,5.0.3,4.1}/...jar.sha1` | HTTP 200；5.2 为 `2ea49e08b876bbd33e0a7ce75c8f371d29e1f10a`，5.0.3 为 `4333508b8dd8ee72aa4e39afa713b3a74579b773`；镜像 `/maven/...jar.sha1` 同值 |

**启动方式与 Java 兼容依据**

- 发布方网站的手动安装说明（`liteloader.com/explore` 的历史文档）与发布方 `versions.json` 的构建条目都声明：主类 `net.minecraft.launchwrapper.Launch`、`tweakClass: com.mumfrey.liteloader.launch.LiteLoaderTweaker`、依赖 `net.minecraft:launchwrapper`（1.10.2/1.12.2 为 1.12；更早版本 1.9/1.11 等）与 `org.ow2.asm:asm-all`（5.2/5.0.3 等），并在原版 `minecraftArguments` 后追加 `--tweakClass com.mumfrey.liteloader.launch.LiteLoaderTweaker`。
- 实测发布的 jar：`META-INF/MANIFEST.MF` 带 `TweakClass: com.mumfrey.liteloader.launch.LiteLoaderTweaker`；1.12.2 产物含 429 个 major 52（Java 8）类、408 个 major 50、86 个 major 49；1.10.2 产物最高 major 50；1.7.10 产物全部 major 50。`launchwrapper-1.12.jar` 全部为 major 50。因此 LiteLoader 1.5.2–1.12.2 与对应原版都可在 Java 8 上运行，1.12.2 **必须** Java 8（Java 7 无法加载 major 52 类）；启动器把 LiteLoader 的 Java 要求固定为 8。
- 版本描述：1.12.2（18416 B，SHA1 `832d95b9f40699d4961394dcf6cf549e65f15dc5`）与 1.10.2（16083 B，SHA1 `819460dcabf1a2e41b0cf65d342b18ad8dc12281`）取自 Mojang 官方清单并核对 SHA1；两者都是旧格式 `minecraftArguments`、声明 `javaVersion {component: jre-legacy, majorVersion: 8}`。生成层时把原版 `minecraftArguments` 原文保留并在末尾追加 `--tweakClass`；原版参数已含 `--tweakClass` 或不是旧格式时拒绝生成。

上述响应已录制为 `tests/fixtures/liteloader/`（`versions.json` 保留原文 16 个游戏版本、全部 release/SNAPSHOT 构建；两个版本描述原文；官方 `.sha1` 文本）。测试不下载、不提交任何 jar。

## 真实安装（一次确认，按允许来源）

### Minecraft 1.12.2 + LiteLoader 1.12.2-SNAPSHOT

```sh
cd build/worktrees/ticket-24
./build/cli/launcher-cli --install 1.12.2 --loader liteloader:1.12.2-SNAPSHOT \
  --game-root build/liteloader-test/game-clean \
  --cache build/liteloader-test/cache-clean \
  --reuse-root /path/to/minecraft-launcher/build/worktrees/ticket-14/build/legacy/game \
  --java-root /path/to/minecraft-launcher/build/worktrees/ticket-14/build/legacy/java \
  --system-java /path/to/minecraft-launcher/build/worktrees/ticket-14/build/legacy/java/jre-legacy-linux/bin/java
```

输出摘要（`build/liteloader-test/install-clean.log`）：

```
  LiteLoader 依赖库：2 项 · 0 B · 可复用 0
  LiteLoader 加载器：1 项 · 0 B · 可复用 0
  加载器描述：1 项 · 884 B · 可复用 0
安装完成：1333 个文件（下载 4、复用 1329）· 总计 174.3 MB · 下载 1.9 MB · 用时 21.0 s
实际来源：官方源 2 个，BMCLAPI 1 个，复用 1329 个，1 个文件已换源
版本目录：.../build/liteloader-test/game-clean/versions/liteloader-1.12.2-SNAPSHOT
加载器：LiteLoader 1.12.2-SNAPSHOT（配置 liteloader-1.12.2-SNAPSHOT，4 个文件）
Java：1.8.0_202（.../ticket-14/build/legacy/java/jre-legacy-linux，来源：复用）
  说明：LiteLoader 官方发行清单 https://dl.liteloader.com/versions/versions.json 当前不可用（HTTP 500 …）；改用文档列出的 BMCLAPI 镜像取得同一份 versions.json（…）。
  说明：LiteLoader 1.12.2-SNAPSHOT 快照版（liteloader-1.12.2-SNAPSHOT，来自发布方 versions.json 与 BMCLAPI 镜像；1.12.2 与 1.10.2 是官网当前列出的快照版与稳定版）
  说明：LiteLoader 通过 launchwrapper 启动：主类 net.minecraft.launchwrapper.Launch，原版启动参数追加 --tweakClass com.mumfrey.liteloader.launch.LiteLoaderTweaker；需要 Java 8。
  说明：官方发布主机 dl.liteloader.com 当前返回 HTTP 500；最新构建文件由 BMCLAPI 镜像保存，自动模式下官方源失败后按文件换到 BMCLAPI，实际来源会显示在安装结果里。
  说明：LiteLoader 的模组（.litemod）不随加载器安装；需要时由玩家放入实例的 mods 目录。
  说明：另有 1 个加载器版本描述由启动器写入，不计入下载来源
```

- 4 个下载 = 两个依赖库（`launchwrapper-1.12.jar` 32 999 B、`asm-all-5.2.jar` 247 787 B，来自官方库/Maven Central，SHA1 与官方 `.sha1` 一致）+ `liteloader-1.12.2-SNAPSHOT.jar`（1.68 MB，官方主机 500 后按文件换到 BMCLAPI，MD5 校验通过）+ 本地写入的层描述；原版 1329 个文件全部只读复用。
- `--verify liteloader-1.12.2-SNAPSHOT` 输出「安装包含 LiteLoader 1.12.2-SNAPSHOT（配置 liteloader-1.12.2-SNAPSHOT）」「旧版启动参数：启动器补齐 classpath、原生库路径与资源目录」「校验通过」。
- 层描述 `versions/liteloader-1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.json`：`inheritsFrom=1.12.2`、`mainClass=net.minecraft.launchwrapper.Launch`、`minecraftArguments` = 1.12.2 原文 + ` --tweakClass com.mumfrey.liteloader.launch.LiteLoaderTweaker`、3 个加载器库（launchwrapper 1.12、asm-all 5.2、`com.mumfrey:liteloader:1.12.2-SNAPSHOT`）；原版 `versions/1.12.2/` 未被改写。
- 第二次安装（自动化用例覆盖，真实根目录重跑）依赖库与层描述全部复用、0 下载。

### Minecraft 1.10.2 + LiteLoader 1.10.2（稳定版）

同一入口，不指定构建，启动器按发布方清单选最新稳定版 1.10.2：

```sh
./build/cli/launcher-cli --install 1.10.2 --loader liteloader \
  --game-root build/liteloader-test/game1102 --cache build/liteloader-test/cache1102 \
  --reuse-root .../ticket-14/build/legacy/game \
  --java-root .../ticket-14/build/legacy/java \
  --system-java .../ticket-14/build/legacy/java/jre-legacy-linux/bin/java
```

输出摘要（`build/liteloader-test/install1102.log`；该次运行早于说明去重的小修，故说明出现两次）：

```
  客户端：1 项 · 8.4 MB · 可复用 0
  依赖库：33 项 · 14.5 MB · 可复用 23
  资源索引：1 项 · 118.6 KB · 可复用 0
  资源对象：1097 项 · 116.8 MB · 可复用 909
  LiteLoader 依赖库：2 项 · 0 B · 可复用 0
  LiteLoader 加载器：1 项 · 0 B · 可复用 0
安装完成：1138 个文件（下载 203、复用 935）· 总计 141.6 MB · 下载 29.7 MB · 用时 85.4 s
实际来源：官方源 201 个，BMCLAPI 1 个，复用 935 个，1 个文件已换源
版本目录：.../build/liteloader-test/game1102/versions/liteloader-1.10.2
加载器：LiteLoader 1.10.2（配置 liteloader-1.10.2，4 个文件）
Java：1.8.0_202（…/jre-legacy-linux，来源：复用）
```

- 镜像 jar MD5 `8a7c21f32d77ee08b393dd3921ced8eb` 与发布方清单一致；依赖 `launchwrapper 1.12`、`asm-all 5.0.3` 来自官方 `.sha1`。
- `--verify liteloader-1.10.2` 输出「安装包含 LiteLoader 1.10.2（配置 liteloader-1.10.2）」「校验通过」。

## 真实启动与点击主菜单（Xvfb :90）

```sh
# 同一次 bash 调用内：启动 Xvfb :90、启动 CLI、等待运行信号、等主菜单、截图、
# 用 XTEST 点窗口内 Singleplayer、再截图；脚本在 build/liteloader-test/launch-proof*.sh。
./build/liteloader-test/launch-proof.sh 80          # 1.12.2-SNAPSHOT
./build/liteloader-test/launch-proof-1102.sh 100    # 1.10.2 稳定版
```

**1.12.2-SNAPSHOT**（`build/liteloader-test/launch.log`，运行约 5 s 取得运行信号）：

```
命令行：.../jre-legacy-linux/bin/java -Djava.library.path=.../instance/.launcher/natives/liteloader-1.12.2-SNAPSHOT-x86_64 -Dminecraft.launcher.brand=local-launcher -Dminecraft.launcher.version=0.1 -Dlog4j.configurationFile=.../assets/log_configs/client-1.12.xml -cp .../versions/1.12.2/1.12.2.jar:...:libraries/net/minecraft/launchwrapper/1.12/launchwrapper-1.12.jar:.../libraries/org/ow2/asm/asm-all/5.2/asm-all-5.2.jar:.../libraries/com/mumfrey/liteloader/1.12.2-SNAPSHOT/liteloader-1.12.2-SNAPSHOT.jar net.minecraft.launchwrapper.Launch --username Steve --version liteloader-1.12.2-SNAPSHOT --gameDir .../instance --assetsDir .../game/assets --assetIndex 1.12 --uuid … --accessToken 0 --userType legacy --versionType snapshot --tweakClass com.mumfrey.liteloader.launch.LiteLoaderTweaker --width 854 --height 480
[3.7] 运行中：游戏已启动
游戏进程 PID：18
内存：启动器 12.3 MB · 游戏 745.0 MB
```

窗口 `Minecraft 1.12.2`（854×480），主菜单（Singleplayer / Multiplayer / Minecraft Realms / Options… / Quit Game，左下 `Minecraft 1.12.2`）：

![Minecraft 1.12.2 + LiteLoader 1.12.2-SNAPSHOT 主菜单](minecraft-1-12-2-liteloader-main-menu.png)

XTEST 点击“Singleplayer”（窗口内 427,232）后进入“Select World”界面，证明主菜单真实可交互：

![点击 Singleplayer 后的 Select World](minecraft-1-12-2-liteloader-select-world.png)

LiteLoader 生效日志（`instance/logs/latest.log` 原文）：

```
[11:37:55] [main/INFO]: Loading tweak class name com.mumfrey.liteloader.launch.LiteLoaderTweaker
[11:37:55] [main/INFO]: Using primary tweak class name com.mumfrey.liteloader.launch.LiteLoaderTweaker
[11:37:55] [main/INFO]: Calling tweak class com.mumfrey.liteloader.launch.LiteLoaderTweaker
[11:37:55] [main/INFO]: Bootstrapping LiteLoader 1.12.2
[11:37:55] [main/INFO]: LiteLoader begin PREINIT...
[11:37:55] [main/INFO]: LiteLoader 1.12.2 starting up...
[11:37:57] [main/INFO]: Setting user: Steve
[11:37:59] [main/INFO]: LWJGL Version: 2.9.4
[11:38:05] [main/INFO]: LiteLoader begin INIT...
[11:38:06] [main/INFO]: Mod class discovery completed
[11:38:06] [main/INFO]: LiteLoader begin POSTINIT...
[11:38:06] [main/INFO]: Discovered 0 total mod(s), injected 0 tweak(s)
[11:38:06] [main/INFO]: No mod classes were found. Not loading any mods.
[11:38:07] [main/INFO]: Reloading ResourceManager: Default, LiteLoader
```

**1.10.2 稳定版**（`build/liteloader-test/launch1102.log`，4.2 s 取得运行信号）：

- 窗口 `Minecraft 1.10.2`（854×480）。主菜单截图（llvmpipe 下 1.10.2 首次进入主菜单较慢：第一次在运行信号后 30 s 截到 Mojang 启动画面；第二次等 62 s 后截到主菜单）：

  ![Minecraft 1.10.2 + LiteLoader 1.10.2 主菜单](minecraft-1-10-2-liteloader-main-menu.png)

- 同样用 XTEST 点击“Singleplayer”进入“Select World”：

  ![1.10.2 点击 Singleplayer 后的 Select World](minecraft-1-10-2-liteloader-select-world.png)

- 生效日志（`instance1102/logs/latest.log` 原文节选）：

```
[11:42:41] [main/INFO]: Loading tweak class name com.mumfrey.liteloader.launch.LiteLoaderTweaker
[11:42:41] [main/INFO]: Bootstrapping LiteLoader 1.10.2
[11:42:41] [main/INFO]: LiteLoader 1.10.2 starting up...
[11:42:44] [Client thread/INFO]: Setting user: Steve
[11:42:46] [Client thread/INFO]: LWJGL Version: 2.9.4
[11:42:58] [Client thread/INFO]: LiteLoader begin INIT...
[11:42:59] [Client thread/INFO]: Mod class discovery completed
[11:42:59] [Client thread/INFO]: LiteLoader begin POSTINIT...
[11:42:59] [Client thread/INFO]: Discovered 0 total mod(s), injected 0 tweak(s)
[11:42:59] [Client thread/INFO]: No mod classes were found. Not loading any mods.
[11:43:06] [Client thread/INFO]: Reloading ResourceManager: Default, LiteLoader
```

非致命项：离线身份下 Realms 授权失败、`Narrator` 缺 `libflite`、无音频设备时 OpenAL 走空输出（`ALSOFT_DRIVERS=null`），与工单 02/14/17 的既有结论一致。1.12.2 日志里 LiteLoader 枚举手柄时 JInput 在无 `/dev/input` 的 Xvfb 环境抛出 `NullPointerException`（`net.java.games.input.LinuxEnvironmentPlugin`），LiteLoader 捕获后继续启动，不影响进入菜单与交互；1.10.2 本次日志没有该异常。游戏在 `--wait` 到时后由启动器停止，未人工关闭窗口。

## 自动化覆盖

- `tests/tst_liteloader.cpp`（17 项）配 `tests/fixtures/liteloader/`：
  - 发布方清单：1.12.2 只有快照、1.10.2 有稳定版+快照且默认推荐稳定版、1.7.10 的 5 个历史 release；官方主机 500 时只额外请求一次 BMCLAPI 镜像并记录原因；镜像/官方都失败且无缓存时同时给出两个来源的原因；清单缓存回落；1.20.1 等未收录版本说明只支持到 1.12.2。
  - 真实 1.12.2/1.10.2 元数据：定义 launchwrapper 层（`inheritsFrom`、主类、原版 `minecraftArguments` + tweakClass、3 个库、时间/类型）、jar 相对路径与 MD5（1.12.2 `1420785e…`、1.10.2 `8a7c21f3…`）、依赖 `.sha1`（launchwrapper `111e7b…`、asm 5.2 `2ea49e…`、asm 5.0.3 `4333508b…`）、未声明大小；不指定构建时 1.10.2 选稳定版、1.12.2 选唯一快照；显式 1.10.2-SNAPSHOT 保留选择并提示镜像只有最新稳定版。
  - 拒绝路径：未知构建、未收录版本、缺 launchwrapper、非法 tweak 类（解析阶段即拒）、依赖 `.sha1` 缺失、非旧格式原版、原版参数已含 `--tweakClass`；这些都在写文件前失败。
  - 来源：`sourceUrl` 对 `dl.liteloader.com`、`repo.liteloader.com`、Maven Central 的 BMCLAPI 映射；逐文件目标顺序；LiteLoader 类别在 BMCLAPI 可用。
  - 安装：真实下载/校验/发布路径（用小文件替换清单 MD5 与依赖 SHA1，不提交 jar）：9 个文件（原版 5 + 2 依赖 + jar + 层描述），实际来源「官方源 5 个，BMCLAPI 1 个，复用 2 个，1 个文件已换源」，第二次全部复用；镜像不可用时原版可用、不写层/不标成功、重试只补缺项；MD5 不符时拒绝发布且不留下 jar/层。
  - 继承、识别与就绪：`mcmeta::resolveVersion` 识别 `LiteLoader` 版本；就绪报告 `安装包含 LiteLoader …` 与旧版参数提示；缺 jar 时就绪失败并指出 `liteloader`。
  - 启动：假 Java 捕获的参数里主类为 launchwrapper、classpath 含 launchwrapper/asm/liteloader/原版 jar、`-Djava.library.path`、`--tweakClass`、`--version liteloader-1.12.2-SNAPSHOT`。
  - 预览：LiteLoader 加载器/依赖分类与说明、Java 8、模组边界；1.20.1 无匹配发行版时预览报原因。
- `tests/tst_home.cpp` 新增 2 项：真实版本浏览器选择 1.12.2 + LiteLoader，预览/确认写明 LiteLoader、launchwrapper、Java 8 与 `.litemod` 边界，取消不写文件；1.20.1 下说明没有 LiteLoader 发行版且原版仍可安装。
- `tests/tst_download.cpp` 新增 2 项：MD5 内容标识允许按文件换源且不符时拒绝发布；MD5 相符的已有文件零网络复用、被篡改后重下。`tests/tst_liteloader.pro` 已接入 `scripts/check.sh`。
- 相关回归：`tst_download` 31、`tst_catalog` 12、`tst_install` 29、`tst_layers` 8、`tst_fabric` 22、`tst_quilt` 22、`tst_home` 53 通过（合并 d6e50dd 后最终 `scripts/check.sh` 共 21 个套件、439 项，`importzip` 1 项跳过）；一次并行负载下 `tst_fabric` 的启动参数捕获用例重跑即过（既有假 Java 时序抖动，与本工单改动无关）。

## 未验证与边界

- 实机只覆盖 Linux AMD64 + Minecraft 1.12.2（LiteLoader 1.12.2-SNAPSHOT，Java 8，Xvfb/llvmpipe）与 1.10.2（LiteLoader 1.10.2 稳定版）。1.9.4、1.8、1.7.10、1.7.2、1.6.4、1.6.2、1.5.2 以及 1.11–1.12.1 仅核对清单/镜像哈希或自动化规则，未实机启动，保持**待验证**。
- 未安装第三方 `.litemod`；LiteLoader 生效由 tweaker 日志、`Bootstrapping LiteLoader`、`LiteLoader begin PREINIT/INIT/POSTINIT`、`Reloading ResourceManager: Default, LiteLoader`、主菜单真实点击与启动命令行确认，不是模组运行证据。
- 更早的历史构建（如 1.7.10_00–_03、1.10.2-SNAPSHOT 等）在发布方清单里可核对，但 2026-12-22 官方主机 500、BMCLAPI 镜像只保存每个游戏版本的最新构建，无法取得发布文件；选择它们会在下载阶段报告缺项（自动化用可控 404 覆盖），**待发布方恢复或出现可核验来源**。
- 未验证 Windows、macOS、ARM64（原生或转译），未验证 Java 17+ 运行旧版（按发布方字节码与原版要求限 Java 8）。
- 锁定来源（工单 09）的缺项暂停/本地补件/临时换源未合入本分支：LiteLoader 类别在 BMCLAPI 可用，自动模式官方失败后按文件换源已实测；锁定官方源时官方主机仍 500，应按工单 09 的缺项路径处理；发行清单取数在官方失败后回落 BMCLAPI 镜像（未区分 09 的锁定元数据策略），合并 09 后需复验。
- 1.10.2 安装时通过 `reuse-root` 复用了复用目录里同哈希的文件 935 个（工单 14 的 1.12.2 等已校验副本），另下载 202 个（官方 201 + BMCLAPI 1）并由启动器本地写入 1 个层描述；1.12.2 的 1329 个原版文件全部来自工单 14 的实机验证副本。
- Xvfb 无窗口管理器；真实桌面上的窗口管理语义归工单 17。截图在 `docs/evidence/`，原始日志、脚本与未裁剪截图在已忽略的 `build/worktrees/ticket-24/build/liteloader-test/`。
