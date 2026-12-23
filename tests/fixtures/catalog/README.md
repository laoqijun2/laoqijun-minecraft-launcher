# 版本清单夹具

这些文件来自 Mojang 官方服务，抓取日期为 2026 年 12 月 21 日。自动化测试只读取本目录，不发起网络请求。取数接缝见 `src/catalog.h` 的 `CatalogFetch`。

| 文件 | 来源 | 处理 |
| --- | --- | --- |
| `version_manifest_v2.json` | https://piston-meta.mojang.com/mc/game/version_manifest_v2.json | 原样保存，共 936 个版本标识 |
| `1.20.1.json` | 清单中 `1.20.1` 的 `versions[].url` | 裁剪为预览相关字段：保留 id、type、time、assets、assetIndex、downloads.client、javaVersion、全部 libraries、logging、mainClass、minimumLauncherVersion、complianceLevel；删除启动参数与 server/mappings 下载项 |
| `1.6.4.json` | 清单中 `1.6.4` 的 `versions[].url` | 同上裁剪。该版本描述没有 `javaVersion`，用于覆盖缺少 Java 声明 |
| `3D Shareware v1.34.json` | 清单中 `3D Shareware v1.34` 的 `versions[].url` | 同上裁剪。用于覆盖带空格的特殊版本标识 |
| `a1.2.6.json` | 清单中 `a1.2.6` 的 `versions[].url` | 原样保存（仅调整字段顺序与格式），保留 `minecraftArguments`。用于覆盖远古 Alpha |
| `b1.7.3.json` | 清单中 `b1.7.3` 的 `versions[].url` | 原样保存（仅调整字段顺序与格式），保留 `minecraftArguments`。用于覆盖远古 Beta |
| `pre-1.6.json` | `a1.2.6.json` 的 `assetIndex.url` | 原样保存（74091 字节），其 SHA1 与版本描述声明一致，用于核对本地资源复用 |
| `legacy.json` | `1.6.4.json` 的 `assetIndex.url` | 原样保存（109634 字节），其 SHA1 与版本描述声明一致，带 `virtual` 标记，用于核对旧资源布局 |

裁剪只删除预览不读取的字段，保留字段内容与官方响应一致。版本描述中的 `sha1` 仍指向官方原始文件，夹具内容因此不再与 `sha1` 相符；缓存按清单声明的 `sha1` 命名，预览不校验缓存内容，避免测试夹具与缓存命名互相依赖。
