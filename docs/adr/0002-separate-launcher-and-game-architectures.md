# 分别选择启动器与游戏的运行架构

启动器在 Windows、Linux 和 macOS 上都提供 AMD64 与 ARM64 原生版本。部分旧游戏缺少 ARM64 原生库，[Mojang 的 Java 运行时清单](https://launchermeta.mojang.com/v1/products/java-runtime/2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json)也没有覆盖全部平台。例如 [Minecraft 1.12.2 的版本描述](https://piston-meta.mojang.com/v1/packages/832d95b9f40699d4961394dcf6cf549e65f15dc5/1.12.2.json)没有列出专用的 ARM64 游戏库。

启动器始终原生运行。游戏优先使用适配本机的 Java 和原生库，官方缺包时可采用经过验证的兼容库。若仍有缺口且系统支持 x64 转译，整个游戏进程改用 x64 的 Java 和配套原生库。

启动前核对 Java 与原生库的架构。找不到可用组合时，列出缺失组件及可行的处理方法，保留已有实例。只有实际通过启动验证的组合才标记为已验证。
