# 工单 26：自动补齐模组前置库（Fabric API）证据

2026-12-22 在 Linux AMD64（CachyOS，内核 `7.3.9-1-cachyos`，Qt 6.12.1）上，从实例的
`fabric.mod.json` 真实声明预览并补齐 Fabric API，再用实际 AppleSkin 与 Fabric API
进入 Minecraft 1.20.1 + Fabric Loader 0.20.1 主菜单。实现基于集成分支
`spec/qt-launcher`（合并 `d6e50dd` 统一 ZIP、`60961e5` 锁定来源/断点续传），未改写
父工作树中的真实游戏目录或 Java。

**预览与确认的分工（验收第 12 条修订）**：预览只查询 Modrinth 官方版本元数据并读取
本地已验证缓存，**不下载任何 JAR**；它列出待下载的确切候选、大小与 SHA1，并标明 JAR
声明待安装前核对。确认阶段只获取预览选定的那一个候选，核对包身份与版本、内部
`fabricloader`/`java`/`minecraft` 约束、内嵌模块、必要关联依赖与双向不兼容声明，全部
通过才发布到实例；确认发现坏声明时保留原件、不写入任何文件。没有明确子模块依据的
依赖保守列为「待核实」，确认读到候选 JAR 的内嵌模块后再核对，不冒充已满足。

## 验收环境与隔离

- 真实游戏只读复用父工作树 `build/worktrees/ticket-20/build/fabric-test/game`
  （Minecraft 1.20.1 + Fabric Loader 0.20.1），真实 Java 只读复用父工作树
  `build/real-test/java/java-runtime-gamma-linux`（OpenJDK 17.0.21.1）。
- 模组输入、缓存、实例、日志与截图都在本工作树 `build/ticket26-real/`（`build/` 已忽略）；
  仓库不提交任何 Mojang、Fabric API、AppleSkin 或其他上游二进制。
- Xvfb 使用工单 17 验证过的解包二进制
  `build/worktrees/ticket-17-validation/build/xvfb/usr/bin/Xvfb`（`start-xvfb.sh` 的
  Mesa/llvmpipe 环境），独立显示 `:88`，不占用用户桌面。
- 离线身份 `Steve`；未改动系统 Java、系统目录或用户桌面。

## 上游来源与核对（2026-12-22 实测）

| 来源 | 核对结果 |
| --- | --- |
| Modrinth 项目 `fabric-api`（id `P7dR8mSH`） | Fabric 官方安装文档指向的官方分发渠道（Fabric Wiki 说明可从 CurseForge 或 Modrinth 下载；本实现只接入 Modrinth）。`GET https://api.modrinth.com/v2/project/fabric-api/version?game_versions=["1.20.1"]&loaders=["fabric"]` 返回 29 个版本，最新为 `0.92.13+1.20.1`；记录在 `tests/fixtures/moddeps/modrinth-fabric-api-1.20.1.json`。 |
| `fabric-api-0.92.13+1.20.1.jar` | 2,137,259 B，SHA1 `075a98bb7ad393f2965f10a129302074e1d61074`；`fabric.mod.json`：`id=fabric-api`、`provides=["fabric"]`、`version=0.92.13+1.20.1`、`depends={fabricloader: ">=0.16.10", java: ">=17", minecraft: ">=1.20 <1.20.2-"}`，含 53 个 `META-INF/jars/*` 内嵌模块。 |
| `fabric-api-0.92.12+1.20.1.jar`（旧版本冲突样例） | 2,137,232 B，SHA1 `3e9cdd3e2f827ca9a259df9eb8e31949437b6bd4`；同一 `fabric.mod.json` 约束。 |
| Modrinth 项目 `appleskin`（id `EsAfCjCV`） | 实际发布的小模组 `2.5.2+mc1.20.1`，文件 `appleskin-fabric-mc1.20.1-2.5.2.jar` 1,097,240 B，SHA1 `f859bb13130788ae2dc2e76a9c80c89e4bbbef5f`；声明 `depends={fabricloader: ">=0.14.21", fabric-api: "*"}`（另有内嵌 `cloth-config 11.1.136`）。元数据记录在 `tests/fixtures/moddeps/appleskin-fabric.mod.json`。 |
| 自造隔离测试模组 | `ticket26-demo-mod-1.0.0.jar`（声明 `fabricloader >=0.14.21`、`minecraft 1.20.1`、`java >=17`、`fabric-api >=0.90.0`）、`ticket26-strict-api`（精确要求 `fabric-api =0.92.13+1.20.1`）、`ticket26-unknown-dep`（要求 `some-unknown-lib >=2.0`）、`ticket26-incomplete`（无 `fabric.mod.json`）。都是无类文件/入口点的良性 JAR，仅用于重放待处理路径；不包含上游代码。 |

下载地址只接受 `https://cdn.modrinth.com/data/P7dR8mSH/versions/...`；每个候选 JAR
在发布到缓存前核对 Modrinth 返回的 SHA1 与大小。`fabric` 与 `fabric-api` 两个模组 id
合并成一个前置库（旧版 Fabric API 的 id 为 `fabric`，1.19.2 起改为 `fabric-api`）。

## 自动化测试（-j1 构建与运行）

```sh
qmake6 -o build/moddeps/Makefile tests/moddeps.pro && make -j1 -C build/moddeps
./build/moddeps/tst_moddeps -silent          # 25 passed
qmake6 -o build/ui/Makefile tests/ui.pro && make -j1 -C build/ui
./build/ui/tst_home -silent                  # 57 passed（含 2 项模组窗口流程）
qmake6 -o build/zip/Makefile tests/zip.pro && make -j1 -C build/zip
./build/zip/tst_zip -silent                  # 11 passed
```

`tst_moddeps` 25 项覆盖：

- 版本谓词：`*`、精确版本、`>`/`>=`/`<`/`<=`、`~`、`^`、`x` 通配符、空格 AND、数组 OR、
  构建元数据忽略、非法约束（区间运算符配通配符/非语义化版本）被区分。
- 真实声明读取：AppleSkin 与 Fabric API 夹具的 id/版本/`depends`/`provides`；缺
  `fabric.mod.json`、JSON 损坏、`schemaVersion` 非 1、`depends` 类型错误、仅有
  `quilt.mod.json` 均被拒绝并说明。
- 清单区分：Fabric Loader（`loader`）、Minecraft（`game`）、Java（`java`）、
  所选模组、Fabric API（`api` 角色）与普通前置库；已满足、待下载、待核实、无法确认来源、
  冲突、不兼容、声明不完整与受下载源限制分别列出。
- **预览不下载 JAR**：`previewNeverDownloadsJarsAndConfirmFetchesOnlyTheSelectedCandidate`
  用注入 `DownloadFetch` 断言官方版本列表查询后 `downloadRequests == 0`、缓存目录不存在；
  待下载项列出确切候选/大小/SHA1 且 `verifyAtConfirm=true`、说明含「未下载 JAR」「全部通过
  才写入实例」；确认只发一次 JAR 请求（`downloadRequests == 1`），核对通过后写入实例。
  `duplicateDependenciesDownloadOnce` 同样断言预览 0 次、确认 1 次。
- **确认核对坏声明并保留原件**：
  `confirmRejectsBadCandidateDeclarationIdentityAndConflicts` 对四种坏候选 JAR——错误包
  身份、内部 `fabricloader` 声明不符（`>=0.99.0`）、候选还依赖未满足的
  `some-missing-lib`、候选 `breaks` 命中所选 AppleSkin——断言预览因只读官方元数据而不
  阻塞；确认只取一个候选后拒绝，错误说明原因，`mods/keep-existing.jar` 内容不变，未写入
  AppleSkin 或候选 JAR，且坏候选缓存被撤销、不留下 `.jar/.part/.validator`。
- **无明确子模块依据时保守待核实**：
  `unverifiedSubmoduleWithoutCandidateEvidenceBlocksConfirm` 中模组同时声明
  `fabric-api` 与 `fabric-api-base`，预览不下载 JAR，`fabric-api-base` 状态为「待核实」
  且非阻塞（不冒充已满足）；确认取得的候选 JAR 没有内嵌该模块时拒绝写入并保留原件。
  `previewReadsVerifiedLocalCacheAndResolvesSubmoduleWithoutDownload` 预置通过 SHA1/大小
  核对的缓存 JAR（含内嵌 `fabric-api-base`）：预览读取缓存得到明确依据，子模块已满足，
  确认不下载任何 JAR 并写入两个文件。
- 补齐与重放：缺少 Fabric API 时确认只下载一次并写入所选模组与前置库；再次预览/确认
  变成已存在/已满足且不再访问网络或写文件；AppleSkin + 自造模组同时声明
  `fabric-api`/旧别名 `fabric` 时只解析为一个依赖、一次下载。
- 保护：已安装旧版 Fabric API 不满足约束时冲突且不覆盖旧文件；两个提供者同时
  提供 `fabric-api` 时冲突；同名但内容不同的文件不被覆盖；所选模组同 id 多版本
  冲突；未知来源前置库、声明不完整、环境不兼容（Fabric Loader/Minecraft/Java）
  都阻塞确认且不写任何文件。
- 内嵌模块与不兼容声明：对已缓存/已安装的 Fabric API 读取内嵌 `fabric-api-base` 后解析
  为满足；`breaks` 声明命中所选模组时列出双方并阻止。
- 来源策略与续传：锁定「仅 BMCLAPI」时不向 Modrinth/其 CDN 发请求，缺失 Fabric API
  标为「受下载源限制」；实例 mods 目录里已有的有效 Fabric API 仍可作为本地补件复用；
  「仅官方源」允许取得。确认时模拟在 1024 字节中断的下载：第二次带 `offset=1024` 与
  `If-Range` validator 续传，缓存只发布通过 SHA1/大小核对的完整 JAR，不留下
  `.part`/`.validator`（预览阶段为 0 次下载）。

`tst_home` 新增 2 项：从首页「添加模组」打开真实 `ModDependencyDialog`，选择
AppleSkin 后预览列出 Fabric API 待下载，确认后只写实例 mods 目录（来源游戏目录不变，
下载一次）；预置同名但内容不同的旧文件时预览标冲突、确认按钮禁用、取消后旧文件与
原件保持不变。

覆盖的规格条款：

- 用户故事 17/18、B04 第一条：清单分别列出 Fabric Loader、模组、API 与兼容必要
  前置库，区分已满足与待下载（`previewSeparatesLoaderGameJavaModAndApi`、UI 预览）。
- B04 第二条：玩家确认后取得缺少兼容依赖；多模组共用同一兼容前置库只补齐一次；进入
  游戏后核对依赖已满足（`confirmAddsChosenModAndApiThenReplaysAsAlreadySatisfied`、
  `duplicateDependenciesDownloadOnce`、`previewNeverDownloadsJarsAndConfirmFetchesOnlyTheSelectedCandidate`、
  UI 确认、真实启动 Mod 列表）。预览不提前下载 JAR，确认只获取选中的一个候选。
- B04 第三条：声明不完整、版本要求冲突、来源未知时指出相关模组与待处理项，不猜测
  版本、不覆盖现有文件；确认取得 JAR 后发现包身份/内部声明/关联冲突/必要依赖/待核实
  模块不符时保留原件（`incompleteDeclarationsAreListedAndBlockInstall`、
  `conflictingConstraintsAreReportedWithoutGuessing`、
  `unknownDependencyIsListedAsUnresolvedWithoutGuessing`、
  `installedIncompatibleApiIsConflictAndNeverOverwritten`、
  `sameFileNameExistingDifferentContentIsConflict`、
  `confirmRejectsBadCandidateDeclarationIdentityAndConflicts`、
  `unverifiedSubmoduleWithoutCandidateEvidenceBlocksConfirm`、真实 CLI 重放）。
- B04 第四条：同一统一入口 `ModDependencyApp`（CLI `--mod-add`、Qt 首页）重放缺少、
  已有、重复、冲突依赖，核对安装结果与受保护原件。

## 真实 CLI 重放（统一入口）

命令模板（路径均为本工作树与父工作树只读素材）：

```sh
./build/cli/launcher-cli \
  --mod-add build/ticket26-real/mod-input/AppleSkin-2.5.2+mc1.20.1.jar \
  [--mod-add build/ticket26-real/mod-input/ticket26-demo-mod-1.0.0.jar] \
  --instance build/ticket26-real/instance-v2 \
  --version-dir /path/to/minecraft-launcher/build/worktrees/ticket-20/build/fabric-test/game/versions/fabric-loader-0.20.1-1.20.1 \
  --java /path/to/minecraft-launcher/build/real-test/java/java-runtime-gamma-linux/bin/java \
  --cache build/ticket26-real/cache-v2 [--mods-confirm]
```

1. **缺少——仅预览**（空缓存 `cache-v2`、空实例 `instance-v2`；不加 `--mods-confirm`）：

   ```
   目标：Minecraft 1.20.1 · Fabric Loader 0.20.1 · Java 17.0.21.1
   所选模组：
     [待添加] AppleSkin（appleskin 2.5.2+mc1.20.1）· AppleSkin-2.5.2+mc1.20.1.jar
     [待添加] Ticket 26 dependency demo（ticket26-demo-mod 1.0.0）· ticket26-demo-mod-1.0.0.jar
   组件与前置库：
     [已满足] Fabric Loader（fabricloader） 0.20.1 · 要求：appleskin: >=0.14.21；ticket26-demo-mod: >=0.14.21
     [已满足] Minecraft（minecraft） 1.20.1 · 要求：ticket26-demo-mod: 1.20.1
     [已满足] Java（java） 17.0.21.1 · 要求：ticket26-demo-mod: >=17
     [待下载] Fabric API（fabric-api） 0.92.13+1.20.1 · 来源：Modrinth 官方 Fabric API 发布（项目 fabric-api）
              · 要求：appleskin: *；ticket26-demo-mod: >=0.90.0
              · 文件：fabric-api-0.92.13+1.20.1.jar（2.0 MB）
              · 来自 Modrinth 官方项目 fabric-api；预览只读取官方版本元数据，未下载 JAR。
                确认后只取得该候选并核对包身份、fabricloader/java/minecraft 声明、内嵌模块与关联冲突，
                全部通过才写入实例
   待处理项：无
   待安装前核对：1 项（预览不下载 JAR；确认后只取得计划候选，核对包身份、fabricloader/java/minecraft
   声明、内嵌模块与关联冲突，全部通过才写入实例）
   安装清单：添加 2 个模组，下载 1 个前置库（2.0 MB）
   说明：
     · 候选 0.92.13+1.20.1 的 JAR 声明（包身份、fabricloader/java/minecraft 约束与内嵌模块）
       未在预览中下载核对；确认后只取得该候选并核对，全部通过才写入实例
   （仅预览，未写入实例；加 --mods-confirm 确认添加并补齐前置库）
   ```

   预览后核对磁盘：`cache-v2/moddeps/files` **不存在**，`instance-v2` **不存在**——预览
   没有下载任何 JAR，也没有写实例。

2. **缺少——确认**（同一命令加 `--mods-confirm`）：

   ```
   确认执行：仅写入实例 mods 目录，不覆盖已有文件…
   已写入 mods：AppleSkin-2.5.2+mc1.20.1.jar、ticket26-demo-mod-1.0.0.jar、fabric-api-0.92.13+1.20.1.jar
   结果：新增 3 个文件，复用/已满足 0 个，下载前置库 1 个（2.0 MB）
   说明：已核对候选 JAR 的包身份、fabricloader/java/minecraft 声明、内嵌模块与关联不兼容声明：Fabric API 0.92.13+1.20.1
   ```

   确认后缓存 `cache-v2/moddeps/files/075a98bb….jar` 恰好 1 个 JAR（2,137,259 B）；实例
   mods 目录 SHA1 与上游发布一致（AppleSkin `f859bb…`、Fabric API `075a98…`）。

3. **已有/重复重放**——同一命令再次执行（缓存与实例已就绪）：已存在 AppleSkin、已满足
   Fabric API（`来源：已安装 mods/fabric-api-0.92.13+1.20.1.jar`）、新增 0、复用 3、0 下载，
   不再访问网络。多模组共用 Fabric API 只下载一次（上例 2 个模组、1 次前置库下载）。

4. **冲突**——实例预置真实旧版 `fabric-api-0.92.12+1.20.1.jar`，添加要求精确
   `=0.92.13+1.20.1` 的自造模组：

   ```
   [冲突] Fabric API（fabric-api） 0.92.12+1.20.1 · 来源：已安装 mods/fabric-api-0.92.12+1.20.1.jar
          · 要求：ticket26-strict-api: =0.92.13+1.20.1
          · 实例已安装 fabric-api-0.92.12+1.20.1.jar（0.92.12+1.20.1），但不满足 ticket26-strict-api: =0.92.13+1.20.1；不会覆盖现有文件
   错误：存在待处理项，未添加或覆盖任何文件。
   ```

   旧文件确认前后 SHA1 都是 `3e9cdd…`，未被覆盖或删除；实例 mods 仍只有该文件。

5. **来源未知**——只声明 `some-unknown-lib >=2.0` 的模组：

   ```
   [无法确认来源] some-unknown-lib · 来源：未知 · 要求：ticket26-unknown-dep: >=2.0
     · 没有已知来源可以提供 some-unknown-lib；不会猜测版本或自动下载。请手动取得对应的前置库后再添加模组
   错误：存在待处理项，未添加或覆盖任何文件。
   ```

   实例目录未创建，未访问 Modrinth。

6. **声明不完整**——无 `fabric.mod.json` 的 JAR：

   ```
   [声明不完整] ticket26-incomplete-1.0.0.jar · JAR 里没有 fabric.mod.json，无法确定模组声明
   错误：存在待处理项，未添加或覆盖任何文件。
   ```

7. **歧义**（同一逻辑在 `tst_moddeps` 覆盖；真实样例重放于修改前）：实例 mods 目录同时有
   真实 0.92.12 与 0.92.13 两个 Fabric API 时：

   ```
   [冲突] Fabric API（fabric-api） 0.92.12+1.20.1
     · 多个已存在的模组同时提供 fabric-api（fabric-api-0.92.12+1.20.1.jar、fabric-api-0.92.13+1.20.1.jar）；无法确定使用哪一个，不会覆盖现有文件
   错误：存在待处理项，未添加或覆盖任何文件。
   ```

8. **锁定下载源**——`--source bmclapi --lock-source`（仅 BMCLAPI，空实例/空缓存）：

   ```
   预览模组前置库（… · 下载源：仅 BMCLAPI）
   [受下载源限制] Fabric API（fabric-api） · 要求：appleskin: *
     · 当前下载源为「仅 BMCLAPI」，Modrinth 官方 CDN 不在该来源的选择内；不会静默改用其它来源。
       请把下载源切换为自动或仅官方源，或手动把已验证的 Fabric API JAR 放入实例 mods 目录后重试
   错误：存在待处理项，未添加或覆盖任何文件。
   ```

   没有向 Modrinth API 或 CDN 发出请求，实例目录未创建；已有 Fabric API 的实例在
   锁定 BMCLAPI 时仍可直接复用（`tst_moddeps` 覆盖）。

**确认发现坏声明**：真实 Modrinth 发布包声明正确，无法从真实来源制造坏包；该路径由
`tst_moddeps` 的注入坏候选 JAR 覆盖（错误包身份、内部加载器声明不符、缺少必要依赖、
`breaks` 命中、待核实子模块未被候选提供）。这些用例都断言：预览不下载；确认只取一个
候选后失败；错误说明具体原因；原有 `keep-existing.jar` 字节不变；未写入所选模组/候选；
坏缓存被撤销。

## 真实玩家可见的预览/确认界面

`ModDependencyDialog` 由真实 `httpFetch()`/`httpDownloadFetch()` 驱动，在 offscreen
Qt 平台渲染并截图（同一窗口控件也由 `tst_home` 在首页流程中驱动）。

- 预览截图 [`26-mod-dialog-preview.png`](26-mod-dialog-preview.png)：真实 Modrinth API
  元数据 + 空缓存，显示所选 AppleSkin、已满足的 Fabric Loader/Minecraft/Java、待下载的
  Fabric API 0.92.13+1.20.1（来源：Modrinth 官方 Fabric API 发布）及「确认后核对 1 项
  候选 JAR 声明/待核实依赖，通过后才写入实例」；该次预览后缓存目录为空。
- 确认后截图 [`26-mod-dialog-installed.png`](26-mod-dialog-installed.png)：状态行「已完成：
  新增 2 个文件，下载前置库 1 个」，实例 mods 目录出现 AppleSkin 与 Fabric API。
  该次复核使用本地已验证缓存（见下）；真实网络从 Modrinth 下载并核对后写入由下面
  CLI 确认结果与 `tst_home` 覆盖。

限制：本会话沙箱里 Qt 的 xcb 平台插件连接 Xvfb 时挂起（`xprop`/Xvfb 正常），因此
真实桌面/Xvfb 上的 Qt 窗口截图未取得；上面的截图用同一真实窗口控件在 offscreen 平台
渲染，网络取数、校验、写入与 `tst_home` 的模态窗口流程都是真实实现。真实 Xvfb 用于
下面的游戏启动验证。

## 真实启动（Xvfb :88）与游戏内加载证据

用同一最终 `launcher-cli`（在 `build/ticket26-real/instance-v2` 上添加 AppleSkin、自造
演示模组，经“预览不下载 → 确认只取一个候选并核对”补齐 Fabric API 0.92.13，再以
Fabric 身份启动）：

```sh
DISPLAY=:88 LIBGL_ALWAYS_SOFTWARE=1 ALSOFT_DRIVERS=null ./build/cli/launcher-cli \
  --launch fabric-loader-0.20.1-1.20.1 \
  --version-dir <父工作树>/build/worktrees/ticket-20/build/fabric-test/game/versions/fabric-loader-0.20.1-1.20.1 \
  --instance build/ticket26-real/instance-v2 \
  --java <父工作树>/build/real-test/java/java-runtime-gamma-linux/bin/java \
  --player Steve --wait 65 --width 854 --height 480
```

启动器输出：`[38.0] 运行中：游戏已启动`，游戏进程 PID 18，运行 65 秒后由启动器停止
（退出码 143，游戏日志 `build/ticket26-real/instance-v2/logs/launcher-20261222-132849.log`）。
游戏日志原文（`latest.log` 同内容）：

```
Loading Minecraft 1.20.1 with Fabric Loader 0.20.1
Loading 62 mods:
    - appleskin 2.5.2+mc1.20.1
       \-- cloth-config 11.1.136
            \-- cloth-basic-math 0.6.1
    - fabric-api 0.92.13+1.20.1
       |-- fabric-api-base 0.4.32+1802ada577
       |-- fabric-api-lookup-api-v1 1.6.37+1802ada577
       ...
       \-- fabric-transitive-access-wideners-v1 4.3.2+1802ada577
    - fabricloader 0.20.1
       \-- mixinextras 0.5.5
    - java 17
    - minecraft 1.20.1
    - ticket26-demo-mod 1.0.0
Setting user: Steve
Reloading ResourceManager: vanilla, fabric (appleskin, cloth-config, fabric-api, fabric-api-base, ...)
```

`fabric-api` 及其内嵌模块被 Fabric Loader 识别、`appleskin` 与本次补齐的 `fabric-api`
都在 Mod 列表与 `Reloading ResourceManager` 的 `fabric (...)` 列表里，说明依赖在进入
游戏后确实已满足。通过 XTest 点击引导界面的 Continue 后抓到主菜单截图：
[`minecraft-1-20-1-fabric-api-mods-main-menu.png`](minecraft-1-20-1-fabric-api-mods-main-menu.png)
（Singleplayer / Multiplayer / Minecraft Realms / Options / Quit Game，右上角 splash
`Yay, you did it!`）。

## 未验证与交接

- 只验证 Linux AMD64 + Minecraft 1.20.1 + Fabric Loader 0.20.1 + Java 17.0.21.1；未验证
  Windows/macOS/ARM64、其他游戏版本、Quilt/Forge/NeoForge/LiteLoader 实例的模组前置库。
- 真实桌面/Xvfb 上的 Qt 对话框截图未取得（沙箱 xcb 插件挂起）；对话框用 offscreen
  渲染真实控件并驱动真实网络，首页流程由 `tst_home` 真实控件覆盖。复截确认后截图时
  本机到 `cdn.modrinth.com` 的 IPv4 路径很慢/停滞（curl 走 IPv6 正常），该次复核改为
  读取本地已验证缓存；真实网络下载、SHA1 核对与确认后写入由 CLI 的 `--mods-confirm`
  （`cache-v2`，0 缓存起步）与 `tst_home`/`tst_moddeps` 覆盖。
- 只接入 Modrinth 作为 Fabric API 的已知来源（未接入 CurseForge，需 API key/发布方
  许可）；其他前置库不自动解析，只列出未知来源。预览不下载候选 JAR，因此包身份、
  内部声明与内嵌模块的核对发生在确认阶段；只声明 Fabric API 子模块 id 且未直接声明
  `fabric-api`/`fabric` 的模组不会自动映射到来源；与待下载 Fabric API 同时声明的未知
  依赖在无明确子模块依据时保守列为「待核实」，确认后候选未提供则拒绝写入。
- 不处理模组之间的传递前置库（候选 JAR 自身的非环境依赖只按已安装/所选模组与已取得
  候选核对，不递归下载），不自动安装/更换 Fabric Loader 或 Java，不自动移除或覆盖已有
  模组；版本更新需玩家自行移除旧文件。
- 模组下载的断点续传覆盖缓存 `.part` + ETag/Last-Modified 续传；真实网络在下载中途
  杀进程后的跨进程续传未实测（由 `tst_moddeps` 的确定性响应覆盖）。锁定「仅 BMCLAPI」
  时只支持复用实例 mods 目录里已有的有效 JAR，没有单独的本地补件选择器。
- `tst_home` 全量 57 项、`tst_moddeps` 25 项、`tst_zip` 11 项在本工作树通过；没有在
  本分支重跑 `scripts/check.sh` 的全部套件（合入的 Forge/OptiFine/导入 ZIP 等套件由
  集成基线验证）。
- 真实产物只在本工作树 `build/ticket26-real/`；仓库中的 `tests/fixtures/moddeps/`
  只包含 Modrinth 响应与 `fabric.mod.json` 元数据夹具，不包含任何上游 JAR。
