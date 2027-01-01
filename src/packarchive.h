#pragma once

#include "packtypes.h"

namespace packs {

// 解压时的资源上限。默认值足以容纳普通整合包，又能挡住异常压缩包撑爆磁盘。
// 测试通过 unpackArchive 传入更小的值验证每一条上限，不必制造超大内容。
struct UnpackLimits {
    qint64 maxEntryBytes = 2LL * 1024 * 1024 * 1024;  // 单个文件解压后的上限
    qint64 maxTotalBytes = 8LL * 1024 * 1024 * 1024;  // 全部文件解压后的总上限
    int maxEntries = 50000;                          // 条目（含目录）总数上限
};

// 与 unpack 相同，但可以指定上限。只接受 zip（含 .mrpack）与 7z 的内容，
// 不按扩展名判断；拒绝穿越、绝对路径、符号/硬链接、重复条目，失败或取消时
// 清理已经写出的内容，不留下半包。
bool unpackArchive(const QString &archive, const QString &root, const Context &ctx,
                   QString *error, const UnpackLimits &limits = {});

// ============================ LQJ 导出布局 ============================
// writeLqj 写出普通 .7z（LZMA2，最高压缩级别）：
//
//   game.txt     minecraft=<游戏版本> / loader=<none|fabric|...> / loaderVersion=<加载器版本>
//                存在组件声明时追加单行 components=<紧凑 JSON>；旧包或未声明时不写这一行。
//   name.txt     name=<整合包名> / icon=<图标名或地址，原样保存> / description=<描述>
//   version.txt  一行整合包版本
//   mods.txt     每行一个 packs::modLine 生成的紧凑 JSON（只含带来源 ID 的远程模组；
//                始终写出，没有远程模组时是零字节文件）
//   data/        作者勾选的实例文件和目录，保持相对实例根目录的原样路径与内容
//   data/.lqj-patches/<hash>.jar  随包补丁保留区：只由 componentPlan 中 bundled=true 的补丁
//                经组件重载的 patchFiles 授权后写入；普通勾选路径不会进入该目录。
//
// 组件计划（game.txt 的 components=）是紧凑单行 JSON 对象，字段均可选：
//   {"schema":1,"lwjgl":"...","optiFine":"...",
//    "patches":[{"hash":"<sha256>","name":"<纯 JAR 文件名>","enabled":true,"bundled":true}],
//    "replacement":{"hash":"<sha256>","name":"<纯 JAR 文件名>","enabled":true}}
// normalizeComponentPlan() 校验并规范化该字符串（parse 与 writeLqj 共用）：不接受 URL、
// 绝对路径、命令、Java 参数、未知组件、非法 hash、重名或越界大小；随包补丁名称不得是
// OptiFine、探针或原版核心。替换 JAR、OptiFine 与探针不可随包：replacement 不能带
// bundled；补丁与替换 JAR 也不能共用同一 hash（替换 JAR 的字节不能借补丁重复分发）。
// 随包补丁只能由 instanceRoot/.launcher/components 下的本地 JAR 提供，
// patchFiles 的 key 为小写 SHA256，value 为绝对路径；只有声明中 bundled=true 的补丁会
// 校验 SHA256 后归档，其余 patchFiles 条目与其它目录一律忽略。writeLqj 还会按已声明的
// replacement hash 核对每个随包文件：内容相同（文件名可以不同）的文件不作为 data/ 普通
// 文件随包，显式选中时拒绝。
// parse 会把 bundled=true 的补丁还原为 manifest.files 中 componentKind="patch"、source
// 非空（相对源根，如 data/.lqj-patches/<hash>.jar）、path=".lqj-patches/<hash>.jar" 的
// 普通记录；保留区里任何未声明、命名或哈希不符、非普通 JAR 的条目都拒绝，且保留区条目
// 绝不会作为普通游戏文件进入 manifest.files。
//
// 文本均为 UTF-8、LF 换行；game.txt、name.txt、version.txt 均以换行结尾；mods.txt
// 的每条记录以换行结尾，没有记录时为零字节。
// description 中的反斜杠写成 \\、换行写成 \\n（CRLF 与单独 CR 也按换行输出），
// 其余值中的换行与 NUL 直接拒绝。name/icon 原样写入，不做转义。
//
// paths 中的每一项是相对 instanceRoot 的普通文件或目录（如 config、saves/世界）。
// 目录递归展开并保留空目录；路径不安全的、包含符号链接的、彼此重复或重叠的
// 条目直接拒绝。远程模组只写入 mods.txt，不复制进 data/：若某个远程模组的 path
// 同时出现在 paths 或其子目录中，data/ 中跳过该文件，以 mods.txt 的记录为准。
// 远程模组 path 必须位于 mods/ 下并带 platform（modrinth/curseforge/ftb）、
// projectId 与 versionId。componentKind 非空的记录是组件专用条目，不写入 mods.txt；
// replacement/optifine 条目的 path 即使出现在 paths 中也会被跳过，显式选中则拒绝。
//
// 导出不会包含输出文件自身（即使它在实例目录或被选中的目录里）。以下内容不会
// 进入 data/：启动器内部目录 .launcher，保留区 .lqj-patches（任何层级），账号/凭据/
// 令牌文件（accounts.json、launcher_accounts.json、credentials、tokens、auth.json 等），
// 日志目录 logs、crash-reports，*.log、*.part、*.part.meta，缓存用的 launcher_profiles.json、
// usercache.json、usernamecache.json，顶层原版核心/共享资源目录 versions、libraries、assets，
// OptiFine 二进制（名称含 optifine 的 JAR，以及改名成 *.jar.disabled 等的同一文件），
// 以及原版核心/服务端 JAR 的典型名称（minecraft.jar、client.jar、server.jar、1.20.1.jar、
// 1.20.1-client.jar、minecraft-1.20.1.jar 等，含 *.disabled 改名）。config/optifine、
// resourcepacks/<包>/optifine 等配置与资源目录、普通模组不算 OptiFine 二进制，可正常随包。
// 显式选中的路径中任一段属于上述名称时直接拒绝，勾选普通目录时内部遇到这些名称则跳过。
// exportablePath() 与上述排除保持一致，供文件树 UI 判断实例内相对路径能否随包；
// exportablePathFor() 另外按当前游戏版本识别客户端/服务端 JAR（writeLqj 与 parse 共用）；
// parse 也拒绝 data/ 中被它们排除的文件，以及内容与已声明替换 JAR 相同的文件。
//
// 导出先校验并收集全部内容，再写入同目录临时文件并原子替换输出；失败或取消时
// 保留原有输出文件（若有），不留半成品。

// 与 exportablePath 相同，并额外按当前游戏版本识别客户端/服务端 JAR（如 minecraft-<版本>.jar、
// <版本>-client.jar，含 *.disabled 改名）；writeLqj 与 parse 的 data/ 校验共用。minecraft 为空
// 时等价于 exportablePath。
bool exportablePathFor(const QString &relative, const QString &minecraft);

} // namespace packs
