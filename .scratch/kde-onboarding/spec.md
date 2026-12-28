# 下载提速、KDE 主题同步与桌面集成、本地登录与首次运行引导

**What to build:** 保持现有 C++ 核心与全部已验收语义（断点续传、校验、锁定下载源、实例隔离、脱敏），同时完成四件事：①显著提升下载吞吐；②实现 **KDE 主题同步**（配色、图标、字体与控件风格跟随当前 KDE 桌面）与 **KDE 桌面集成**（XDG 应用 ID、`.desktop` 入口、窗口类绑定、系统凭据库与桌面门户）；③用本机注入的微软应用接入配置完成持久化登录与多账号管理；④提供参考 Prism Launcher 的条件式首次运行引导。

## 已定决策（2026-12-24 grill-with-docs）

1. 沿用仓库 `.scratch/` 本地 markdown 工单约定；删除临时 GitHub Issues 配置备份。
2. 术语见根目录 `GLOSSARY.md`：「KDE 主题同步」「KDE 桌面集成」「首次运行引导」；Client ID 归入「微软应用接入配置」且由本机未跟踪文件提供。
3. [ADR-0004](../../docs/adr/0004-incremental-kirigami-migration.md)：增量迁移 Kirigami/QML，保留 qmake、C++ 核心与现有 QtTest；推翻工单 30 的 Widgets 结论。
4. 下载：BMCLAPI 优先 + 轻量测速缓存 + 逐文件失败回退；并发 4→6–8；响应流式写 `.part`；元数据并行预取与重试；≥8 MB 文件 Range 分块写入同一 `.part` 并扩展 `.part.meta` 区间记录；429/不支持 206 降级单连接；系统代理（含 KDE `kioslaverc`）+ 应用内覆盖。
5. KDE：全量跟随 KDE 配色、Breeze 图标与字体，移除 `QT_QPA_PLATFORMTHEME=generic` 回退与硬编码 QSS；XDG 应用 ID `org.laoqijun2.local-launcher`，提供 `.desktop` 与 `setDesktopFileName()`。
6. 登录：Client ID 写死在本机未跟踪 `src/auth_local.h`（脚本生成、`.gitignore` 排除，不随 GitHub 同步），环境变量可覆盖；按 [ADR-0003](../../docs/adr/0003-microsoft-oauth-and-encrypted-credentials.md) 与工单 36 补齐 QtKeychain/KWallet 优先、AES-GCM 0600 文件回退、自动静默刷新、多账号并存。
7. 引导：条件式 Kirigami/QML 向导，页面顺序 Java → KDE 外观 → 下载源与代理 → 微软登录（可跳过）→ 完成；`setup.json` 条件页，设置中可重开；不含实例创建。

## 实现工单

- [01 下载吞吐与分块](./issues/01-download-throughput.md)
- [02 KDE 主题同步与桌面集成](./issues/02-kde-theme-and-desktop.md)
- [03 本机 Client ID 与凭据持久化](./issues/03-local-client-id-and-credentials.md)
- [04 Kirigami/QML 增量外壳](./issues/04-kirigami-incremental-shell.md)
- [05 首次运行引导](./issues/05-first-run-wizard.md)
- [06 构建与验证](./issues/06-build-and-validation.md)
