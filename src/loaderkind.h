#pragma once

// 模组加载器家族。区分加载器与前置库：Fabric Loader 是加载器，Fabric API 是前置库，
// 后者不随加载器安装（由模组依赖补齐处理，见工单 26）。
enum class LoaderKind { None, Forge, NeoForge, Fabric, Quilt, LegacyFabric, LiteLoader };
