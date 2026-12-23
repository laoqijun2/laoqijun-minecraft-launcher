# 04: 浏览官方全版本清单

**What to build:** 玩家浏览 Mojang 官方清单中的每个版本，选择具体版本后预览准备游戏需要的内容，能辨认哪些项目还不能确定。

**Blocked by:** 01

**Status:** ready-for-agent

**规格关联** 用户故事 3、4、5、6、23 · A01

- [x] 完整加载清单并保留原始版本标识。能选中正式版、快照、预发布版、候选版、收录的趣味版本、远古 Alpha 和 Beta。
- [x] 选择版本后能看到该版本声明的 Java 要求、游戏文件、资源与依赖，区分可复用项和预计下载量。未知项明确标出。
- [x] 切换版本时预览始终对应当前选择。退出预览不会安装文件或改动现有实例。
- [x] 用同一份可重复读取的清单比对全部版本标识，覆盖特殊命名、缺少 Java 声明和请求失败后重试。请求等待期间首页仍可操作。

## Comments

2026 年 12 月 21 日在 Linux AMD64、Qt 6.12.1 上实现并验证。

**取数接缝**：`src/catalog.h` 定义 `CatalogFetch`（URL → 响应体，失败返回可展示错误）与 `CatalogSetup`。`loadCatalog()` / `previewVersion()` 只依赖这个函数，界面和测试走同一入口。真实 HTTP 实现 `httpFetch()` 单独放在 `src/catalogfetch.cpp`，只有启动器主程序链接它；`tst_catalog` 与 `tst_home` 注入夹具取数函数，不链接、不需要 Qt Network，也不会联网。取数在 `QtConcurrent` 工作线程中执行，结果通过 `QFutureWatcher` 回到界面。

**夹具来源与日期**：`tests/fixtures/catalog/` 中的文件抓取于 2026 年 12 月 21 日。`version_manifest_v2.json` 是 `https://piston-meta.mojang.com/mc/game/version_manifest_v2.json` 的原样副本（936 个版本）；`1.20.1.json`、`1.6.4.json`、`3D Shareware v1.34.json`、`a1.2.6.json` 取自清单中各自的 `versions[].url`，删去预览不读取的启动参数与 server/mappings 下载项；`pre-1.6.json` 是 `a1.2.6` 声明的资源索引原样副本（74091 字节，SHA1 与声明一致）。裁剪字段与用途写在同目录 `README.md`。

**缓存位置**：`QStandardPaths::AppDataLocation/catalog/`。清单缓存为 `version_manifest_v2.json`，版本描述缓存为 `versions/<清单声明的 sha1>.json`（无 sha1 时用净化的版本标识）。取数成功才写缓存；清单取数失败时回落到上次缓存并注明；版本描述优先读缓存。测试用 `QTemporaryDir` 或 `XDG_DATA_HOME` 隔离。缓存写入失败只记说明，不阻断预览。

**预览内容**：Java 要求与运行时组件、客户端、按平台与架构筛选的依赖库及本平台原生库、资源索引、资源对象、日志配置；每类给出声明条目数、声明大小、可复用条目（按「游戏目录」现有文件大小匹配）和未确定条目。预计下载量 = 已知声明大小 − 可复用大小；版本描述未声明 `javaVersion`、大小、资源索引或路径不安全时列入未知项，不猜测。资源对象只有在本地存在与声明 SHA1 相符的资源索引时才逐项核对复用，否则如实显示数量未知并说明按声明总量估算（不假定已下载）。预览只读文件，不下载、不安装。

**自动化**：`tests/catalog.pro`/`tst_catalog` 11 项覆盖全部 936 个版本标识逐条比对（id/type/url/releaseTime/sha1）、特殊命名（`3D Shareware v1.34`、`24w14potato`、`1.RV-Pre1`、`26.4.1-rc-4`、`23w13a_or_b`）、缺少 Java 声明的 1.6.4、可复用与预计下载、远古 Alpha 的本地资源对象复用、请求失败后重试、清单/版本描述缓存回落、预览不改动现有目录；`tst_home` 新增 4 项覆盖取数等待期间首页可操作（非模态）、切换版本丢弃先返回的旧预览、清单失败后重试、关闭浏览器不改动游戏文件。`scripts/check.sh` 与 README 已加入该套件。全量结果：就绪 30、版本清单 11、启动 6、首页 10，共 57 项通过。

**真实接口人工核对**（只读，未纳入自动化）：用 `httpFetch()` 读取真实清单得到 936 个版本、最新正式版/快照 26.4.1；逐个预览 1.20.1、24w14potato、3D Shareware v1.34、1.RV-Pre1、a1.2.6、1.6.4、26.4.1 均成功，Java 要求分别为 17、17、8、8、8、未声明、25，`1.6.4` 的未知项正确标出缺少 `javaVersion`。

**修复说明**：可复用判定只比较文件大小，不比较 SHA1——SHA1 要等确认安装时才校验（`presentFile()` 只比较大小）。

**未完成**：真实下载、校验、安装与从新实例启动仍属工单 05；下载源选择（含 BMCLAPI）属工单 08；原生库在安装与启动阶段的处理、跨版本继承属后续工单；全部真实游戏组合与六平台实机验证仍待验证。本工单不声称任何游戏版本可安装或可运行。
