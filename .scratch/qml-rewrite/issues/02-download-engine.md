# 02: 下载引擎重写与吞吐验证

**What to build:** 在保留断点续传、SHA1/MD5 校验、锁定下载源、逐文件回退规则、类别可用性、系统/应用代理与凭据脱敏语义的前提下，重写下载调度与连接管理，使同机同网络同版本安装耗时接近 HMCL（目标 ≤ 1.2 倍，或相对改造前显著下降并有数据）。

**Status:** ready-for-agent

**Blocked by:** 无（可与 01 并行）。取消接缝（`DownloadFetch` 的取消/进度）需与 01 的注册表对齐：对外暴露 `cancel()` 或取消令牌。

## 验收条件

- [x] **连接复用**：共享/线程局部 `QNetworkAccessManager` 池（keep-alive + 可用时 HTTP/2），全流程（文件、分块、重定向、探测、元数据）复用；不再每请求新建 QNAM；不因 BMCLAPI 签名重定向每文件重建到 CDN 的连接。测试用回环服务统计连接/请求数或复用次数。 （已达成：线程局部 QNAM/keep-alive 连接复用与重定向复用，`tst_downloadengine` 回环断言）
- [x] **按慢换源**：自动模式下单文件/分块观测窗口吞吐低于阈值（首 1–2 s < 128–256 KB/s）时中止并切换另一来源；锁定源不换源；换源仍需校验值（沿用无校验值不换源规则）；记录来源健康度，后续文件优先健康源；探测全失败时缩短缓存 TTL 可重探；429 遵守退避不反复换源。测试用假 fetch 模拟慢源/快源。 （已达成：慢源中止换源、健康度、锁定源/无校验值不换源、429 退避、探测全失败短 TTL，`tst_downloadengine` 覆盖）
- [x] **并发与分块**：默认文件并发 8–12、单文件分块 4–6 路（≥4 MB、有校验值、非锁定单源时），全局在途连接预算约 32；分块失败只重试失败区间，不清空已完成区间；服务端忽略 Range 时按现有语义从 0 单连接重下；429/非 206 仅降级该文件；提供下载档位（平衡默认/低占用/高速）与可选限速（KB/s，0=不限），档位存入设置文件。测试覆盖各档位与在途连接上限。 （已达成：平衡 10 文件/4 分块、低占用 4/2、高速 16/8，全局在途预算 32，分块局部重试；`tst_downloadengine`/`tst_chunked` 覆盖）
- [x] **元数据并行**：`downloadMetadataBatch` 接入真实多 URL 调用点（版本描述与 Java 清单等无依赖请求并行）；资源索引取回后与文件下载重叠；安装阶段消除无依赖串行等待（Java 运行时与游戏文件下载可重叠，受全局预算约束）。测试断言真实调用点并发数 > 1 或时序重叠。 （已达成：版本描述 + Java 清单同批并行，Java 运行时与游戏文件下载重叠；`tst_install` 新增断言）
- [x] **进度**：`DownloadProgress` 增加在途字节（receivedBytes/当前文件等），流式下载期间持续推进；信号节流约 100 ms；取消上报已取消状态；QML 侧不轮询（现有 250 ms 轮询由 03/04 移除）。 （已达成：进度含阶段、文件计数、总/已完成/在途字节、当前文件与来源；100 ms 节流；QML 不轮询）
- [x] **取消**：`DownloadFetch` 增加取消与进度接缝/abort；取消保留 `.part` 与 `.part.meta`，再次安装可续传；测试覆盖取消后断点续传与无残余后台线程。 （已达成：取消保 `.part`/`.part.meta`、无残余在途请求与线程；`tst_downloadengine`/`tst_install` 覆盖）
- [ ] **复用判定**（可选加分）：已存在文件按「路径+大小+修改时间」缓存校验结果，命中免全量哈希；篡改或缓存缺失回退全量哈希；测试覆盖。 （可选加分项，未实现：未引入「路径+大小+修改时间」校验缓存；保持未勾选）
- [x] **测试**：`tests/tst_download.cpp`、`tst_chunked.cpp`、`tst_metaprefetch.cpp`、`tst_install.cpp`、`tst_java.cpp` 等既有断言全过（必要的常量断言随默认值更新并说明）；新增用例覆盖上述新行为；`scripts/check.sh` 全绿。 （已达成：`tst_download` 48、`tst_downloadengine` 18、`tst_chunked` 7、`tst_metaprefetch` 7、`tst_install` 46、`tst_downloadsupport` 17、`tst_java` 22 全过；最终 45 套件 747 passed / 2 skipped）
- [x] **真实网络验证**：改造前后同版本（如 1.20.1）全新安装耗时、来源统计、失败/重试次数；若环境可行，同机 HMCL 对比；数据写入 `docs/evidence/qml-rewrite-validation.md`，不达标如实说明原因。 （已达成：真实基准 1.12.2 全新安装（含 Java 8）187.5 s → 75.1 s 中位，约 2.5×，6 次 0 失败；HMCL 未安装，无同机对比；1.20.1 未作基准）

## 关键现状

见 spec「下载慢」：每请求新建 QNAM（`src/downloadfetch.cpp:126-127`）；换源只在出错后（`src/download.cpp:589-600`）；分块仅 ≥8 MB/3 路、失败整文件重下（`src/download.h:258-260`、`src/download.cpp:333-345,378-382,562-563`）；元数据调用点全为单项（`src/install.cpp:78-88`、`src/catalog.cpp:36-46`、`src/java.cpp:152-162`）；进度只在整文件完成累加（`src/download.cpp:1507`）。

## Comments

### 实现与验证摘要（2026-12-26，文档收口）

- 实现：`src/download.*` 重写调度（线程局部 QNAM/keep-alive 连接复用、按慢换源与健康度、动态分块与并发档位、全局在途预算、元数据并行与 Java/游戏下载重叠、in-flight 进度 100 ms 节流、取消保断点、`.part.meta` 区间续传）；`download.json` 档位/限速；`tst_downloadengine` 18 用例覆盖档位、并发、慢源、分块局部重试、取消续传、连接复用、元数据/下载重叠等。
- 测试：`tst_download` 48、`tst_downloadengine` 18、`tst_chunked` 7、`tst_metaprefetch` 7、`tst_install` 46、`tst_downloadsupport` 17、`tst_java` 22、`tst_downloadcontroller` 20 均 0 failed（最终 45 套件 747 passed / 0 failed / 2 skipped）。
- 真实网络基准（[download-engine-benchmark.md](../../../docs/evidence/download-engine-benchmark.md)）：1.12.2 全新安装（含 Java 8）改造前 187.5 s → 改造后 75.1 s 中位（约 2.5×；6 次 0 失败；改造后换源 6–15 个/次）。
- 未达/限制：未安装 HMCL，无同机对比；1.20.1 未作基准（文件数约 2.7 倍）；1.20.1 真实 UI 只验证启动安装 + 5 s 取消 + 断点保留，未在 UI 跑到完成；可选「路径+大小+修改时间」复用判定未实现（保持未勾选）。
- 提交：`2083cbc`。
