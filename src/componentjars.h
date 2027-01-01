#pragma once

#include "componentstate.h"

#include <QString>
#include <functional>

// 实例组件（补丁 / 替换 JAR）的本地缓存与客户端合成。
//
// 只读写实例自己的 .launcher/components/ 目录：
//   blobs/<sha256>.jar     导入并校验过的补丁或替换 JAR（内容寻址，不做任何执行）
//   clients/<key>.jar      按 Plan 合成出的实例客户端 JAR（也是内容寻址：key 由基底与
//                          启用补丁的 SHA256 顺序决定，来源一变即失效）
//   clients/<key>.sha256   对应合成结果的 SHA256，用于发现缓存被破坏后重建
// 共享的游戏客户端 JAR 只读，从不改写；基础 Minecraft 与其他实例都不受影响。
//
// 处理规则：
// - 用 libarchive 读取 JAR/ZIP，不依赖外部 zip/unzip 命令，也不执行包内任何内容。
// - 拒绝符号链接/硬链接/特殊条目、绝对路径、盘符与冒号、反斜杠、`..`、空路径段、
//   控制字符与超长路径；拒绝同一包内的重复条目、仅大小写不同的同名冲突以及文件与
//   目录同名（如 `a` 与 `a/b`）的冲突；拒绝超过条目数、单条目大小、总大小与源文件
//   大小上限的包；读取全部条目数据并校验 CRC，解压后与声明大小不一致也拒绝。
// - 顺序覆盖：后一个补丁中的同名条目替换前面的；禁用的补丁与禁用的替换不参与合成。
// - 输出始终是未签名的 JAR：合并后原签名必然失效，因此去掉 META-INF 下的签名块
//   （*.SF、*.DSA、*.RSA、*.EC、*.SIG、SIG-*）与过期的 META-INF/INDEX.LIST，
//   并保留 MANIFEST.MF 主信息（Main-Class、Launcher-Agent-Class、Multi-Release 等），
//   仅去掉签名摘要属性；后一个来源清单的主属性覆盖前一个，缺少 Manifest-Version 时
//   补 1.0。
// - 合成结果先写入 QSaveFile 临时文件，成功后原子替换；失败或取消不留下半成品。

namespace components {

// 读取/合成 JAR 时的上限。默认值面向正常客户端与补丁；测试可传入更小的值，不必真的
// 制造几百 MiB 的内容来验证每一条上限。
struct JarLimits {
    qint64 maxArchiveBytes = 512LL * 1024 * 1024; // 源 JAR 文件本身的大小
    qint64 maxEntryBytes = 256LL * 1024 * 1024;   // 单个条目解压后的大小
    qint64 maxTotalBytes = 512LL * 1024 * 1024;   // 单个包内全部条目解压后的合计
    int maxEntries = 50000;                       // 单个包的条目数（含目录项）
    int maxPathBytes = 1024;                      // 单条路径的 UTF-8 字节数
    int maxManifestBytes = 1024 * 1024;           // META-INF/MANIFEST.MF 的大小
};

// 组件的缓存路径：<instanceDir>/.launcher/components/blobs/<hash>.jar。
// hash 必须是 64 位小写十六进制 SHA256；否则返回空字符串（调用方不应据此写文件）。
QString artifactPath(const QString &instanceDir, const QString &hash);

// 校验本地 JAR/ZIP 并把原样字节导入实例缓存；成功时 *hash 为小写 SHA256 十六进制。
// 校验失败（危险条目、超量、重复/同名冲突、损坏等）不写出任何缓存文件；
// 已存在且内容与哈希一致的缓存直接复用；内容不一致的损坏缓存会被原子替换。
// 不修改来源文件，不执行包内内容。
bool importArtifact(const QString &instanceDir, const QString &path, QString *hash,
                    QString *error, const JarLimits &limits = {});

// 按 Plan 准备本实例实际使用的客户端 JAR，成功时 *clientJar 为可放进 classpath 的路径：
//   - 没有启用的替换与启用的补丁时返回 baseJar 本身（不写缓存，共享客户端只读）；
//   - 只有启用的替换、没有补丁时返回该替换的缓存路径（字节不变，保留原有签名）；
//   - 其余情况以替换（启用且非空）或 baseJar 为基底，按 patches 顺序覆盖启用的补丁，
//     合并结果写入 clients/<key>.jar 并返回其路径。
// 禁用项不参与合成；替换/补丁哈希必须是已导入本实例缓存的 64 位小写 SHA256。
// 基底或任一来源内容变化时 key 随之变化，旧合成结果不会被复用；缓存文件被破坏时
// 自动重建。已存在且摘要校验通过的合成缓存直接复用，不再重新读取组件；组件缓存
// 与哈希不一致只在需要重新合成时拒绝。取消时返回 false 且 error 为「已取消」，
// 不留下半成品。
bool prepareClient(const Plan &plan, const QString &instanceDir, const QString &baseJar,
                   QString *clientJar, QString *error,
                   const std::function<bool()> &cancelled = {},
                   const JarLimits &limits = {});

// 该 Plan 是否需要准备实例客户端 JAR：启用了非空替换，或存在启用的非空补丁。
// 加载器、OptiFine、LWJGL 等组件由各自模块处理，不在此列。
bool hasCoreChange(const Plan &plan);

} // namespace components
