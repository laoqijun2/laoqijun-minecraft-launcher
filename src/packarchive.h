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
//   name.txt     name=<整合包名> / icon=<图标名或地址，原样保存> / description=<描述>
//   version.txt  一行整合包版本
//   mods.txt     每行一个 packs::modLine 生成的紧凑 JSON（只含带来源 ID 的远程模组；
//                始终写出，没有远程模组时是零字节文件）
//   data/        作者勾选的实例文件和目录，保持相对实例根目录的原样路径与内容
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
// projectId 与 versionId。
//
// 导出不会包含输出文件自身（即使它在实例目录或被选中的目录里）。以下内容不会
// 进入 data/：启动器内部目录 .launcher，账号/凭据/令牌文件（accounts.json、
// launcher_accounts.json、credentials、tokens、auth.json 等），日志目录 logs、
// crash-reports，*.log、*.part、*.part.meta，以及缓存用的 launcher_profiles.json、
// usercache.json、usernamecache.json。显式选中的路径中任一段属于这些名称时直接拒绝，
// 勾选普通目录时内部遇到这些名称则跳过。
//
// 导出先校验并收集全部内容，再写入同目录临时文件并原子替换输出；失败或取消时
// 保留原有输出文件（若有），不留半成品。

} // namespace packs
