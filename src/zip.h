#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

// 解压限制：默认值足以容纳游戏原生库，又挡住异常压缩包把磁盘或内存撑爆。
// 测试可以传入更小的值来验证每一条上限，不必真的制造 2 GiB 内容。
struct ZipLimits {
    qint64 maxArchiveBytes = 512LL * 1024 * 1024;
    qint64 maxEntryBytes = 512LL * 1024 * 1024;
    qint64 maxTotalBytes = 2LL * 1024 * 1024 * 1024;
    int maxEntries = 20000;
};

// 压缩包里的一个文件条目（只读中央目录即可得到，不需要解压）。
struct ZipEntry {
    QString name;
    qint64 size = 0;
};

// Extracts every regular file of a zip archive, skipping META-INF entries.
// Supports the stored and deflated methods that game archives use.
// cancelled 可选：返回 true 时在条目之间停止解压并返回 false（error 为「已取消」），
// 由调用方清理已写出的半成品目录；不传时行为与原来一致。
bool extractZip(const QString &archivePath, const QString &destination, QString *error,
                const ZipLimits &limits = {},
                const std::function<bool()> &cancelled = {});

// 只读中央目录，列出压缩包里的全部常规文件条目（目录项不列出，META-INF 如实列出）。
// 路径越界（`..`、反斜杠、盘符或绝对路径）、条目异常或超出上限时返回 false，
// 说明原因且不写出任何文件：调用方可以据此拒绝不受信任的压缩包。
// 导入实验版包时由 ImportApp 自己过滤不参与导入的 META-INF 条目。
bool listZip(const QString &archivePath, QList<ZipEntry> *entries, QString *error,
             const ZipLimits &limits = {});

// 读取压缩包里指定的单个文件条目，不解压其余条目；查找范围包括 META-INF。
// 用于在不运行安装包的前提下检查其中的元数据（OptiFine 的清单、内嵌版本与启动器库）。
// found 表示条目是否存在；找不到不是错误。压缩包损坏、条目过大或不支持的压缩方式
// 返回 false，并通过 error 说明。
bool readZipEntry(const QString &archivePath, const QString &entryName, QByteArray *content,
                  bool *found, QString *error = nullptr, const ZipLimits &limits = {});

// 列出压缩包里的全部常规文件条目（包括 META-INF；目录项不列出）。与 listZip 共用
// 同一套中央目录解析与校验；保留该入口供只取名字的调用方使用。
bool listZipEntries(const QString &archivePath, QStringList *names, QString *error = nullptr,
                    const ZipLimits &limits = {});
