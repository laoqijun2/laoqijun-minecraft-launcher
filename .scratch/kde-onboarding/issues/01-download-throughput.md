# 01: 下载吞吐优化与单文件分块并行

**What to build:** 在不破坏「锁定下载源」「断点续传 `.part`/`.part.meta`」「SHA1/MD5 校验」「凭据隔离」的前提下，提高下载速度。

**Status:** ready-for-agent

## 验收条件

- [x] 安装前对官方源与 BMCLAPI 做轻量测速并缓存结果；默认选优（本机 BMCLAPI 连接更快），逐文件失败时按类别规则自动回退官方源，保留「自动/仅官方源/仅 BMCLAPI」锁定选择。
- [x] 文件并发从 4 提到 6–8；下载响应流式写入 `.part`，不再把整个文件累积在内存 `QByteArray`。
- [ ] 元数据并行预取并带重试：已实现可复用的 `downloadMetadataBatch`（有界并发接缝）并接入四类元数据取数路径做单项瞬时重试，但现有生产调用点均为单项批次或存在先后 URL 依赖，尚未把并发批次（concurrency > 1）接入真实多 URL 生产调用点；单元测试 `tst_metaprefetch` 已覆盖并发行为。
- [x] ≥8 MB 文件启用多连接 Range 分块，写入同一 `.part` 的不同偏移；扩展 `.part.meta`（schema 升级并兼容旧 schema=1）记录已完成区间；全部完成后按原 SHA1/MD5 校验；不支持 206 或遇 429 时自动降级单连接并遵守退避。
- [x] 支持系统代理（Qt 默认 + KDE `kioslaverc`）及应用内覆盖（直连/系统/自定义 HTTP/SOCKS5 + 认证），凭据不进日志与诊断；Qt 网络请求显式走代理。
- [x] 补充单元测试覆盖分块区间合并、降级、代理配置与锁定源语义。

## Comments

- `src/download.h` / `src/download.cpp` 新增 `downloadMetadataBatch`（`MetadataPrefetchItem` / `MetadataPrefetchOptions` / `MetadataPrefetchResult`）：有界并发（局部 `QThreadPool` 受 `concurrency` 限制）、按输入顺序返回、同一来源遇瞬时错误（429、5xx、超时、网络中断）重试并退避、404/403 不重试；逐项沿用 `downloadMetadata` 的来源策略、锁定 gating、逐项临时换源与恢复动作。`downloadMetadata` 本身行为不变（重试数为 0）。
- 已接入四类元数据的取数路径：`src/catalog.cpp`（版本清单、版本描述）与 `src/install.cpp`（版本描述、资源索引、Java 运行时清单）、`src/java.cpp`（Java 运行时清单安装路径）均改为单项 `downloadMetadataBatch`，额外重试一次瞬时错误；`httpFetch()` 仍保留代理、15 s 传输超时与 3 次重试（含 429 退避）。
- 复审修正：`httpFetch()` 降为 2 次尝试（首次 + 1 次重试），避免与单项批次重试叠加放大；`src/authfetch.cpp` 也应用 `effectiveProxyConfig()` 代理。
- 复审修正：`src/download.cpp` `fetchChunked()` 改为 `QThreadPool` + `QtConcurrent::run` 有界并发（最多 `options.chunkCount` 路 Range 请求），以 `QMutex` 串行化 `.part.meta` 区间更新；429/非 206/短分块仍降级单连接。`tst_chunked` 新增并发重叠断言与最终 SHA1 校验；`tst_download` 新增本机 429 错误正文流式写入用例，验证不会污染 `.part` 断点。
- 多项独立元数据的并发批次目前作为可复用接缝提供，由 `tests/tst_metaprefetch.cpp` 覆盖；现有安装/目录调用点的 URL 存在先后依赖（资源索引地址来自版本描述），或界面对请求序列有严格断言，因此尚未把并发批次接入真实调用点，避免回归。
- 新增 `tests/tst_metaprefetch.cpp` 与 `tests/metaprefetch.pro`（已加入 `scripts/check.sh`），通过注入 `DownloadJsonFetch` 覆盖并发执行、并发上限、瞬时重试与 404 不重试、锁定 gating 与单项授权、类别顺序与来源规则；全部通过。
- 新增 `tests/tst_chunked.cpp` 覆盖 ≥8 MB 分块、区间续传、429/非 206 降级；`tests/tst_downloadsupport.cpp` 覆盖代理解析、脱敏与区间工具；全部通过。
- 真实下载吞吐与代理实测仍待完成（≥8 MB Range 分块的真实网络证据见 `docs/evidence/integrated-validation.md`，本次链路未测得提速）。
- 集成分支收尾：`integration/kde-onboarding` @ `092be36`，最终验证 `scripts/check.sh` 34 套 / 668 passed / 0 failed / 2 项按设计跳过（`importzip` 真实包、`compat` 冻结缓存），`qmllint` 与 `desktop-file-validate` 均通过。证据见 [docs/evidence/integrated-validation.md](../../../docs/evidence/integrated-validation.md) 与 [docs/evidence/kde-session-theme-validation.md](../../../docs/evidence/kde-session-theme-validation.md)。
- 6 项验收条件中 5 项 `[x]` 已完成（轻量测速与源锁定/回退、文件并发 4→6–8 与流式 `.part`、≥8 MB 并发 Range 分块与 `.part.meta` 区间续传/校验/降级、系统与应用内代理及凭据隔离、单元测试覆盖）；剩余 `[ ]`「元数据并行预取」有意保持未勾选：`downloadMetadataBatch` 作为有界并发接缝已由 `tst_metaprefetch` 覆盖并接入四类元数据的单项瞬时重试，但现有生产调用点均为单项批次或存在先后 URL 依赖，未把 concurrency > 1 的真实多 URL 并发批次接入生产路径，勾选会高估已完成范围。真实网络 ≥8 MB 并发分块已验证 SHA1 正确，但本次链路 2010.67 ms 慢于单连接 1527.14 ms，不声称提速。
