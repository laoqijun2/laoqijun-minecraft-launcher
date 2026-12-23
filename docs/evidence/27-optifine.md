# 工单 27：独立安装 OptiFine 的实机证据

记录时间：2026-12-22。范围只覆盖下列组合；其他游戏版本、平台与自动来源仍为待验证。

## 环境与素材

- Linux AMD64（KDE Wayland 会话，游戏经 XWayland 显示）、软件渲染（llvmpipe）、无音频设备。
- Minecraft 1.20.1 与 Java 17 复用父目录 `build/real-test/` 的只读产物：Java `17.0.21.1`、
  客户端 `1.20.1.jar`。为了验证不改动父目录，游戏装到任务管理的
  `build/ticket27-real/game-merged`：复制 `versions/1.20.1`、硬链接 `libraries/`、符号链接
  只读的 `assets/`，Java 直接用父目录的可执行文件。`build/real-test/game` 下没有出现任何
  OptiFine 文件，基线 `1.20.1.jar` 的 SHA1 在安装前后同为
  `0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838`。
- OptiFine 安装包由玩家流程从官方页面取得：`https://optifine.net/downloads` 的 1.20.1
  行 `OptiFine HD U I6`，经其 `(Mirror)` 的 `adloadx` 页面下载。文件为
  `OptiFine_1.20.1_HD_U_I6.jar`，7,145,205 字节，SHA1
  `227914ab1037762eae44a2e66a568b87d7a02365`。安装包只保存在已忽略的 `build/` 下用于
  本地验证，**没有提交到仓库**；启动器不打包、不转载 OptiFine 安装包。
- 自动获取分支没有可用的真实发布方许可来源，因此只用可控夹具验证：测试核对来源必须是
  HTTPS、直指已确认的官方文件名、带完整 SHA1 与大小，并登记发布方/许可说明；执行安装器前
  再次核对下载内容。默认不登记任何自动来源；命令行与未来的界面按官网地址与本地包接续。
- 以下安装、校验与启动均在 ticket-27 合并 `spec/qt-launcher`（`820c665`，合并提交
  `976e124`）后重新构建的命令行与游戏模块上复跑；`game-merged` 是该构建新建的隔离根。

## 真实安装包元数据（只读检查，不执行安装包）

`inspectOptiFinePackage` 在运行安装器前只读 JAR 内的条目：

- `META-INF/MANIFEST.MF`：`Main-Class: optifine.InstallerFrame`；
- `optifine/Installer.class`、`optifine/InstallerFrame.class`、`optifine/Patcher.class`、
  `optifine/OptiFineTweaker.class`；
- `notch/net/optifine/Config.class` 内的 `OptiFine_1.20.1_HD_U_I6`（与官方安装器相同的
  版本定位方式；同时接受 `net/`、`srg/`、根 `Config.class` 与 `VersionThread.class`，
  覆盖 1.12.2、1.16.5、1.18.2、1.20.1 的真实布局）；
- `launchwrapper-of.txt` = `2.3` 与 `launchwrapper-of-2.3.jar`；
- `patch.cfg` 与 `patch/` 下的 `.xdelta` 补丁。

由内嵌版本推出游戏版本 `1.20.1`、构建 `HD_U_I6`、版本标识
`1.20.1-OptiFine_HD_U_I6`。选错游戏版本或构建时在运行安装器前拒绝。

## 手动接续与安装

清单与安装走同一个公开入口（`buildOptiFineInstallPlan` → `installOptiFine`；命令行模式
`--install-optifine` 只是调用它们）：

```
$ ./build/cli/launcher-cli --install-optifine 1.20.1:HD_U_I6 \
    --game-root .../build/ticket27-real/game-merged \
    --java .../build/real-test/java/java-runtime-gamma-linux/bin/java \
    --optifine-package .../build/ticket27-real/package/OptiFine_1.20.1_HD_U_I6.jar
安装清单：
  Minecraft：1.20.1 · OptiFine：OptiFine_1.20.1_HD_U_I6（OptiFine HD U I6）· 独立安装，不需要模组加载器
  版本标识：1.20.1-OptiFine_HD_U_I6 · 目标：.../build/ticket27-real/game-merged
  Java：Java 17（java-runtime-gamma）
  待下载：0 字节 · 安装包：待选择（以所选文件为准） · 可复用：23063891 字节
  原版游戏（复用）：2 项 · 23063891 字节 · 可复用 2
  OptiFine 安装包：1 项 · 0 字节 · 可复用 0
  OptiFine 安装产物：4 项 · 0 字节 · 可复用 0
  取得方式：未登记允许自动获取 OptiFine 安装包的发布来源。请前往官方下载页
    https://optifine.net/downloads 下载与 Minecraft 1.20.1 匹配的
    OptiFine_1.20.1_HD_U_I6.jar，然后选择该本地安装包继续；已确认的游戏、OptiFine
    版本、Java 与目标目录会保留。
[OptiFine] 正在运行官方 OptiFine 安装器…
OptiFine 安装完成：1.20.1-OptiFine_HD_U_I6 · 版本目录：.../build/ticket27-real/game-merged/versions/1.20.1-OptiFine_HD_U_I6
安装包：.../OptiFine_1.20.1_HD_U_I6.jar（SHA1 227914ab1037762eae44a2e66a568b87d7a02365 · 7145205 字节 · 玩家选择的本地文件）
```

安装时把原始安装包复制到隔离根
`game-merged/.launcher/optifine-staging/1.20.1-OptiFine_HD_U_I6/package/`，在隔离的
`.minecraft` 里放入原版 `1.20.1` 的版本描述与客户端副本以及 `launcher_profiles.json`
标记，然后以官方安装包自带的入口运行：

```
java -Djava.awt.headless=true -Duser.home=<隔离 user.home> \
     -cp <暂存的原始安装包> optifine.Installer
```

（Windows 同时把 `APPDATA` 指向隔离目录；官方安装器没有目标目录参数，只按
`user.home`/`APPDATA` 定位 `.minecraft`。）

安装器只在隔离目录写出 `versions/1.20.1-OptiFine_HD_U_I6/`（版本描述、复制的客户端）、
`libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar`
（6,658,372 字节，4,049 个条目）与
`libraries/optifine/launchwrapper-of/2.3/launchwrapper-of-2.3.jar`（15,930 字节）。
启动器核对版本描述（id、inheritsFrom、launchwrapper 主类、`--tweakClass
optifine.OptiFineTweaker`、两个 OptiFine 依赖）、复制的客户端与 SHA1、OptiFine 库内的
`OptiFineTweaker`/已打补丁游戏类/内嵌版本、launchwrapper 的 `Launch.class` 后，只发布
这 4 个产物；不发布 `launcher_profiles.json`。隔离目录清理完毕，`.launcher` 下没有残留
的 staging 或 `.promoting` 标记。原版 `1.20.1` 文件与父目录只读基线未变；已有实例、
其他版本与共享库的保护由 `tst_optifine` 的受控用例逐项核对（见下文）。

```
$ ./build/cli/launcher-cli --verify 1.20.1-OptiFine_HD_U_I6 \
    --game-root .../build/ticket27-real/game-merged \
    --java .../java-runtime-gamma-linux/bin/java
校验 .../build/ticket27-real/game-merged/versions/1.20.1-OptiFine_HD_U_I6（Java：.../java）
安装目录：57 个文件 · 105.7 MB
版本：1.20.1 · Java：17.0.21.1
游戏运行架构：x86_64（原生）
  提示：游戏运行架构：本机 x86_64 原生（Java 与原生库齐备）
校验通过：客户端、依赖库、资源与日志配置与版本描述一致。
```

## 实机启动与 OptiFine 生效证据

实际游戏窗口在根 `build/spec-desktop.lock` 的 `flock --close` 保护下启动；用 EWMH
激活游戏窗口、XTest 点击菜单、游戏内 F2 截图，日志由启动器自己的 `GameLauncher` 记录。

启动命令（`--wait 60` 后由启动器停止游戏）：

```
$ ./build/cli/launcher-cli --launch 1.20.1-OptiFine_HD_U_I6 \
    --game-root .../build/ticket27-real/game-merged \
    --java .../build/real-test/java/java-runtime-gamma-linux/bin/java \
    --instance .../build/ticket27-real/instance-optifine \
    --player Steve --wait 60 --width 854 --height 480
[0.0] 准备中：正在准备启动参数
[0.0] 启动中：游戏进程已创建，等待运行信号
游戏运行架构：x86_64（原生）
[6.7] 运行中：游戏已启动
游戏进程 PID：9
内存：启动器 16.0 MB · 游戏 1406.7 MB
[67.1] 已退出：游戏已退出（代码 143）
```

实际命令行包含 `net.minecraft.launchwrapper.Launch ... --tweakClass
optifine.OptiFineTweaker`，classpath 末尾追加
`libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar` 与
`libraries/optifine/launchwrapper-of/2.3/launchwrapper-of-2.3.jar`。游戏日志
（`instance-optifine/logs/launcher-20261222-044538.log`）原文节选：

```
[OptiFine] OptiFineTweaker: acceptOptions
[OptiFine] OptiFineTweaker: injectIntoClassLoader
[OptiFine] OptiFine ClassTransformer
[OptiFine] OptiFine ZIP file: .../game-merged/libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar
[OptiFine] OptiFineTweaker: getLaunchArguments
[OptiFine] OptiFineTweaker: getLaunchTarget
Setting user: Steve
Backend library: LWJGL version 3.3.1 build 7
[OptiFine] Build: 20231221-120401
[OptiFine] *** Reloading custom textures ***
[OptiFine] Disable Forge light pipeline
```

（`(Reflector) Class not present: net.minecraftforge...` 是独立 OptiFine 未装 Forge 的预期
提示；离线身份出现认证/Realms 提示也与原版证据相同，属预期。）

游戏主菜单左下显示 `Minecraft 1.20.1 (Modded)`：

![OptiFine 1.20.1 主菜单](27-optifine-main-menu.png)

从主菜单 Options → Video Settings 进入画面设置，左下角显示 `OptiFine HD I6 Ultra`，并出现
OptiFine 的画面选项（如 `Smooth Lighting Level: 100%`）：

![OptiFine 视频设置](27-optifine-video-settings.png)

因此实际进入的是可交互的游戏菜单，且 OptiFineTweaker/ClassTransformer 与 OptiFine 视频设置
均已生效。没有进入单人世界；世界内玩法未在本工单验证。截图与日志都在
`build/ticket27-real/`（已 gitignore）生成，截图复制到 `docs/evidence/`。

## 统一入口与错误路径（自动化）

`tests/tst_optifine.cpp`（`tests/optifine.pro`，22 项）通过公开入口
`loadOptiFineCatalog` / `buildOptiFineInstallPlan` / `inspectOptiFinePackage` /
`installOptiFine` / `optiFineProfileReady` 覆盖，全部离线、无真实安装包：

- 目录：解析官方下载页片段（1.20.1 的 I6/I5、1.20.2 预览版、1.21.11），只匹配目标游戏版本，
  预览版不标推荐，N/A 的 Forge 不当作版本号；缓存回落与缺页说明。
- 安装包：真实布局的合成 JAR；识别内嵌版本与 installer 元数据；拒绝不存在、空文件、非 ZIP、
  截断、非 OptiFine 主类、缺 Patcher、缺补丁、缺 launchwrapper 与非法版本标记。
- 清单：对应游戏、OptiFine 版本、Java 17 与待下载量；原版缺失/客户端被改动/旧版
  `minecraftArguments` 时拒绝；1.16.5 无 Java 声明时回退 Java 8 并标注；无法判断时不猜。
- 自动分支：登记来源后清单显示待下载字节；拒绝 HTTP、`adloadx`/`adfoc.us` 下载页、文件名
  不符、缺 SHA1/大小；缓存已核对时待下载 0 字节；下载内容为垃圾、构建不对、SHA1 不符或大小
  不符时，安装器一次都不执行，原实例不变。
- 手动接续：同一入口使用本地包；安装器调用参数、隔离 `.minecraft`、原始包暂存副本、原版
  副本与 `launcher_profiles.json` 标记均被核对；运行期间真实游戏目录尚无 OptiFine 版本或库。
- 出错重选：损坏文件、错误构建（I5 vs I6）、错误游戏版本（1.19.4 vs 1.20.1）依次失败且
  不执行安装器、不改原实例；随后选对包仍用同一份清单成功。
- 安装器失败：退出码 0 但没有产物（官方安装器找不到原版时的行为）、非零退出、缺 OptiFine 库、
  库内嵌版本不符、缺 Tweaker 类、继承错的游戏版本，均在发布前失败；游戏目录与已有实例保持不变。
- 重装/回滚：共享库内容不同时写入前停止；发布被目录阻挡时恢复旧版本目录并清掉标记；
  重装成功不留下备份；实例存档在失败与成功两种情况下都不被改动。
- 启动前检查：完整安装通过；`.promoting` 标记、损坏/缺失库、内嵌版本不符与缺 launchwrapper
  都被识别。

运行：

```sh
qmake6 -o build/optifine/Makefile tests/optifine.pro
make -C build/optifine -j2
./build/optifine/tst_optifine
# Totals: 22 passed, 0 failed, 0 skipped, 0 blacklisted
```

## 未验证与边界

- 没有真实的发布方许可自动来源；自动分支只用可控夹具验证。官方下载页的广告跳转与
  `adloadx` 页面不会被自动来源接受，也不会被绕过。
- 旧版启动参数格式（1.12.2 及更早的 `minecraftArguments`）目前明确拒绝；旧版
  OptiFine 安装器包可以检查，但安装后的启动依赖旧版参数支持（工单 14）后再验证。
- 只在 Linux AMD64 + Minecraft 1.20.1 + Java 17 + OptiFine HD U I6 上实机验证；
  Windows/macOS、其他游戏版本与预览版、Forge/Fabric 组合（工单 28）未验证。
- 本工单完成时启动器界面尚未接入 OptiFine 选择页；本工单提供界面将调用的同一公开接口与命令行入口（界面选择、组合与冲突拦截随后由工单 28 接入），
  组合与界面由工单 28 接入。
