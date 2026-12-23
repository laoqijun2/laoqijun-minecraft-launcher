# LiteLoader 夹具

2026-12-22 从发布方与官方仓库录制，只含 JSON 元数据与校验值文本，不含任何 jar 或游戏文件。

- `versions.json`：发布方发行清单 `https://dl.liteloader.com/versions/versions.json`（22495 字节；
  官方主机本次 HTTP/HTTPS 均返回 500）。内容取自文档列出的 BMCLAPI 镜像
  `https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json`（302 到
  `mirrors.ustc.edu.cn/bmclapi/...`，HTTP 200）。保留原文 16 个游戏版本、全部 release 与
  SNAPSHOT 构建，测试同时核对 1.10.2、1.12.2、1.7.10 等代表构建。
- `1.12.2.json`：Mojang 官方清单的 1.12.2 版本描述（18416 字节，SHA1
  `832d95b9f40699d4961394dcf6cf549e65f15dc5`）；旧格式 `minecraftArguments`、Java 8
  （`jre-legacy`）、无 `javaVersion` 之外的特殊声明。
- `1.10.2.json`：Mojang 官方清单的 1.10.2 版本描述（16083 字节，SHA1
  `819460dcabf1a2e41b0cf65d342b18ad8dc12281`）；旧格式、Java 8。
- `sidecars.json`：官方 Maven 的 `*.jar.sha1` 原文（内容标识）。已核对来源：
  - `net.minecraft:launchwrapper:1.12` → `libraries.minecraft.net/.../launchwrapper-1.12.jar.sha1`
    为 `111e7bea9c968cdb3d06ef4632bf7ff0824d0f36`（jar 32999 字节）；
  - `org.ow2.asm:asm-all:5.2` → `repo.maven.apache.org/maven2/.../asm-all-5.2.jar.sha1`
    为 `2ea49e08b876bbd33e0a7ce75c8f371d29e1f10a`（jar 247787 字节）；
  - `org.ow2.asm:asm-all:5.0.3` 与 `launchwrapper:1.11` 等值同时由 BMCLAPI 镜像的
    `/maven/...jar.sha1` 返回。

安装类测试不提交真实 jar：用测试生成的小文件替换清单里的 MD5 与依赖库 SHA1 后走真实下载、
校验、复用与失败路径；真实元数据测试直接核对上面录制的值与字节数。
