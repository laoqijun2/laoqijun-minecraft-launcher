# 10: 断点续传与安装恢复

**What to build:** 下载中断或解压失败后，玩家可以继续准备游戏，已验证的内容可复用，原先可用的实例及存档保持完整。

**Blocked by:** 05

**Status:** ready-for-agent

**规格关联** 用户故事 37、38、39、60 · A06

- [x] 中断下载并重新打开启动器。来源支持续传且内容一致时从断点继续，内容变化或不支持续传时只重新取得受影响文件。
- [x] 重试时复用已校验文件，重新核对最终内容。未完成或损坏的内容不会被当作可用资源。
- [x] 在解压和安装生效前分别制造失败。原有实例仍可启动，原存档内容一致，玩家能看到失败原因及恢复操作。
- [x] 通过统一入口在隔离数据上重复运行中断、恢复和安装失败场景，核对下载范围、最终内容及原有实例是否仍可用。

## Comments

### 实现（2026-12-22）

- 取数接缝（`src/download.h`）：`DownloadFetch` 从「offset + body + partial」改为 `DownloadResume`（offset 与内容标识）到 `DownloadResponse`（body、partial、validator、totalSize）。失败时 `body` 仍可携带已经收到的内容，引擎把它落成断点。`httpDownloadFetch()`（`src/downloadfetch.cpp`）手动跟随重定向，保证 Range/If-Range 在 BMCLAPI 的签名跳转后仍生效；标准 ETag 优先，官方源改用稳定的 `Last-Modified`，镜像不记录 If-Range 标识，只用普通 Range 续传。
- 断点状态（`src/download.cpp`）：`<目标>.part` 的实际字节数为准，旁边 `<目标>.part.meta`（QSaveFile 原子写入）记录 validator 与 totalSize。重新打开时：来源按 Range 返回 206 且标识一致 → 只取剩余区间；返回 200（忽略 Range 或 If-Range 不匹配）→ 丢弃断点，从头写该文件；内容标识变化（即使不守约的来源仍返回 206）→ 丢弃并重下该文件；没有可验证标识（无清单 SHA1 且无来源标识）→ 重下；416 → 清除断点重试。校验失败的内容绝不发布，`.part` 与 sidecar 一并清理。
- 生效（`activateStagedFile`）：先校验暂存内容，再「原目标改名 `<目标>.old` → 新内容改名目标 → 删除备份」。改名失败恢复原目标；跨文件系统时先复制到目标目录再原子改名。`reuseExistingFile` 也走这条路径，链接/复制失败不再先删除已有目标。
- 崩溃恢复（`recoverDownloadTarget`）：每项下载前执行。目标已存在且通过校验 → 清理多余 `.part`/`.old`；目标缺失、`.part` 完整且通过校验 → 完成生效；目标缺失但 `.old` 是上次可用内容 → 恢复；校验不通过且没有可续内容 → 清理失效残留。下载最终失败时若目标缺失，会把 `.old` 放回目标，保证原有可用文件不因一次失败丢失。
- 安装层（`src/install.*`）：`InstallResult` 增加 `recovered` 与 `recoveryActions`；下载失败时给出「重试只补未完成文件、已校验复用、切换来源、原有实例与存档未改动」，Java 阶段失败给出补运行时的恢复操作；安装只写启动器管理的游戏目录，实例目录与存档从不参与。安装窗口失败时逐行显示原因与操作，首页提示同步；成功摘要显示已恢复的中断下载数。
- 解压（`src/launch.cpp`）：原生库先解压到同级临时目录，全部成功后才替换 `<实例>/.launcher/natives/<版本>-<架构>`；解压失败时清理半成品、保留上一次的原生库、实例与存档，并在失败信息里说明重试/重新安装的恢复路径。
- 与工单 09 合并：保留 09 的来源策略、暂停与本地补件/单文件临时换源；`fetchItem` 先采用玩家提供的本地补件，再恢复上次中断的残留，最后用校验器续传。锁定来源的暂停项仍按 09 的恢复选项处理，10 的恢复计数与失败说明并列展示。

### 测试

- `tests/tst_download.cpp` 45 项（其中 10 项为本工单新增）：`persistsPartialResponseAndResumesFromIt` 验证真实中断只落盘已收内容并带同一标识续传；`resumesFromPersistedPartWithMatchingValidator` 验证重开启动器后的断点续传与再次复用；`refetchesOnlyChangedFileWhenValidatorMismatches`、`restartsWhenChangedSuffixStillLooksPartial` 分别覆盖标识变化时服务端返回 200 与仍返回 206 的情况；`restartsWholeFileWhenSourceIgnoresRange` 覆盖不执行 Range；`restartsStalePartWithoutContentIdentity` 覆盖无标识断点；`completesActivationInterruptedBeforeReplace`、`restoresLastUsableFileWhenTargetIsMissing`、`cleansStaleBackupAfterCompletedActivation` 覆盖崩溃在两次改名之间的三种残留；`keepsTargetAndValidatedContentWhenActivationFails` 用占住 `.old` 的非空目录稳定制造生效失败，验证原目标不变、已校验 `.part` 保留、修复后零请求生效。
- `tests/tst_install.cpp` 33 项（本工单新增 2 项）：中断安装后用确定性夹具恢复（客户端只请求后半段、已校验依赖库零请求、最终内容与清单一致）；失败安装后实例记录、实例目录与存档逐字节不变，旧版本 `checkLocalGame` 仍通过，并断言恢复操作文本。
- `tests/tst_home.cpp` 50 项（本工单新增 1 项）：安装失败时安装窗口显示原因与恢复操作、按钮变为「重试安装」、首页提示同步，失败文件不落成目标也不留下 `.part`。
- `tests/tst_launch.cpp` 17 项（本工单新增 1 项）：损坏原生库压缩包导致解压失败时，上一次原生库与存档原样保留、没有启动游戏进程、没有留下半成品目录。
- 合并 09/10 与 `spec/qt-launcher` 后的干净构建：15 套件 323 项全绿（就绪 32、游戏运行架构 21、清单 14、启动 17、下载 45、Java 22、安装 33、压缩包 11、账号 8、认证 24、窗口 13、实例 14、导入 13、继承层 6、界面 50），0 失败；`-j1/-j2` 定向构建与测试，日志与夹具只写在 `build/`（已 gitignore）。

### 真实请求验证（本机 Linux AMD64，2026-12-22）

- 用同一套下载引擎（`build/real-verify/recover_probe`，未提交，产物在已忽略的 `build/`）对公开文件做只读续传探测，合计 6 个请求，未触发限流。
- 官方源：1.20.1 日志配置 `client-1.12.xml`（888 B，清单 SHA1 `bd65e7…1521`）。完整取得后以 `Range: bytes=444-` 与 `If-Range: Tue, 12 Apr 2022 23:44:23 GMT` 续传，服务端返回 `206` 与 444 B 后缀，拼接后 SHA1 与清单一致。piston-data 的 ETag 为不带引号的 `0x8DA1…`，用它发 If-Range 会被忽略（返回 200），因此引擎优先标准 ETag、官方源回退稳定 `Last-Modified`。把标识改成不匹配值后服务端返回 `200` 完整内容，引擎据此只重下该文件。
- BMCLAPI：1.20.1 资源对象 `panorama_overlay.png`（86 B，SHA1 `9dd323…3b30`）。镜像先返回 302 签名地址；手动跟随并保留 Range 后返回 `206` 与 43 B 后缀，拼接后 SHA1 一致。镜像在跳转后忽略 If-Range，因此该来源不记录续传标识，只用普通 Range，最终内容由清单 SHA1 判定。
- 未在真实网络复现「下载中途进程被终止」：真实探测验证协议行为，进程中断后的落盘、恢复与失败保护由确定性夹具覆盖；未重复执行 1.20.1 全量安装下载（工单 05 已记录 3632 文件 / 701.9 MB）。

### 未完成项与交接

- 解压失败只覆盖实例原生库；模组加载器安装阶段尚未合入（20 起的工单）。
- 真实模拟器/断电场景下的文件系统行为（部分写入、目录改名原子性）以当前 Linux 文件系统实测与夹具为准；Windows/macOS 未实机验证。
