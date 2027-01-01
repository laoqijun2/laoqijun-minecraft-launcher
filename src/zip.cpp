#include "zip.h"

#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QtEndian>
#include <zlib.h>

namespace {
constexpr quint32 localHeader = 0x04034b50;
constexpr quint32 centralHeader = 0x02014b50;
constexpr quint32 endOfCentral = 0x06054b50;

// 中央目录里的一条记录：偏移已经换算成内容起点，解压、列目录与读取单条目共用。
struct ArchiveEntry {
    QString name;
    quint16 method = 0;
    qint64 compressedSize = 0;
    qint64 size = 0;
    qint64 dataOffset = 0;
};

quint16 read16(const QByteArray &data, qint64 offset)
{
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(data.constData()) + offset);
}

quint32 read32(const QByteArray &data, qint64 offset)
{
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(data.constData()) + offset);
}

bool inflateRaw(const QByteArray &input, qint64 expected, QByteArray &output)
{
    output.resize(int(expected));
    z_stream stream{};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) return false;
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = uInt(input.size());
    stream.next_out = reinterpret_cast<Bytef *>(output.data());
    stream.avail_out = uInt(output.size());
    const auto result = inflate(&stream, Z_FINISH);
    inflateEnd(&stream);
    return (result == Z_STREAM_END || result == Z_OK) && stream.total_out == uLong(expected);
}

// 解析并校验中央目录：路径、条目大小与累计解压预算都在这里一次性核对。
// 任何一项不合格都返回 false，调用方据此拒绝整个压缩包。
// 这一步只跳过目录项；META-INF 由调用方按用途决定是否过滤（解压原生库时过滤，
// 列目录与读取安装包元数据时需要看到它）。
bool readDirectory(const QByteArray &data, const ZipLimits &limits,
                   QList<ArchiveEntry> *entries, QString *error)
{
    qint64 end = -1;
    for (qint64 offset = data.size() - 22; offset >= 0 && offset >= data.size() - 65557; --offset) {
        if (read32(data, offset) == endOfCentral) { end = offset; break; }
    }
    if (end < 0) {
        *error = i18n::text("imports.zip.invalid_archive");
        return false;
    }
    const qint64 count = read16(data, end + 10);
    if (count > limits.maxEntries) {
        *error = i18n::text("imports.zip.too_many_entries");
        return false;
    }
    qint64 cursor = read32(data, end + 16);
    // 累计解压预算：单个条目在 512 MiB 内仍可能通过许多条目耗尽磁盘。
    qint64 extractedBytes = 0;
    for (qint64 index = 0; index < count; ++index) {
        if (cursor < 0 || cursor + 46 > data.size() || read32(data, cursor) != centralHeader) {
            *error = i18n::text("imports.zip.corrupt_directory");
            return false;
        }
        const quint16 method = read16(data, cursor + 10);
        const qint64 compressedSize = read32(data, cursor + 20);
        const qint64 size = read32(data, cursor + 24);
        const qint64 nameLength = read16(data, cursor + 28);
        const qint64 extraLength = read16(data, cursor + 30);
        const qint64 commentLength = read16(data, cursor + 32);
        // 目录项里的偏移是 32 位无符号数：按 quint64/qint64 比较，超出 2^31 时不会变成负偏移。
        const qint64 localOffset = read32(data, cursor + 42);
        if (cursor + 46 + nameLength > data.size()) {
            *error = i18n::text("imports.zip.corrupt_directory");
            return false;
        }
        const auto name = QString::fromUtf8(data.mid(int(cursor + 46), int(nameLength)));
        cursor += 46 + nameLength + extraLength + commentLength;
        if (name.endsWith('/')) continue;
        // 反斜杠在 Windows 上是路径分隔符：拒绝它，避免 \..\ 之类绕开检查。
        if (name.isEmpty() || name.contains("..") || name.contains('\\') || name.contains(':')
            || name.startsWith('/') || QDir::cleanPath(name) != name) {
            *error = i18n::text("imports.zip.unsafe_path").arg(name);
            return false;
        }
        // ZIP64 的 0xFFFFFFFF 占位值不在支持范围内：安装包与产物都远小于 4 GiB。
        if (compressedSize == 0xffffffffLL || size == 0xffffffffLL
            || localOffset == 0xffffffffLL) {
            *error = i18n::text("imports.zip.zip64_unsupported");
            return false;
        }
        if (size < 0 || size > limits.maxEntryBytes || compressedSize < 0
            || compressedSize > limits.maxEntryBytes) {
            *error = i18n::text("imports.zip.invalid_entry").arg(name);
            return false;
        }
        extractedBytes += size;
        if (extractedBytes > limits.maxTotalBytes) {
            *error = i18n::text("imports.zip.total_size_exceeded");
            return false;
        }
        if (localOffset + 30 > data.size() || read32(data, localOffset) != localHeader) {
            *error = i18n::text("imports.zip.corrupt_entry").arg(name);
            return false;
        }
        const qint64 start = localOffset + 30 + read16(data, localOffset + 26)
            + read16(data, localOffset + 28);
        if (start < 0 || start + compressedSize > data.size()) {
            *error = i18n::text("imports.zip.entry_out_of_bounds").arg(name);
            return false;
        }
        entries->append(ArchiveEntry{name, method, compressedSize, size, start});
    }
    return true;
}

bool openArchive(const QString &archivePath, const ZipLimits &limits, QByteArray *data,
                 QString *error)
{
    QFile archive(archivePath);
    if (!archive.open(QIODevice::ReadOnly)) {
        *error = i18n::text("imports.zip.open_failed").arg(archivePath);
        return false;
    }
    if (archive.size() > limits.maxArchiveBytes) {
        *error = i18n::text("imports.zip.too_large").arg(archivePath);
        return false;
    }
    *data = archive.readAll();
    return true;
}

bool readArchive(const QString &archivePath, const ZipLimits &limits, QByteArray *data,
                 QList<ArchiveEntry> *entries, QString *error)
{
    if (!openArchive(archivePath, limits, data, error)) return false;
    QString detail;
    if (!readDirectory(*data, limits, entries, &detail)) {
        *error = detail.isEmpty() ? i18n::text("imports.zip.read_failed").arg(archivePath)
                                  : i18n::text("imports.zip.error_with_path").arg(detail, archivePath);
        return false;
    }
    return true;
}

// 取出一个条目的原始内容；压缩方式与解压结果大小都在这里核对。
bool decodeEntry(const QByteArray &data, const ArchiveEntry &entry, QByteArray *content,
                 QString *error)
{
    const auto raw = data.mid(int(entry.dataOffset), int(entry.compressedSize));
    if (entry.method == 0) {
        *content = raw;
    } else if (entry.method == 8) {
        if (!inflateRaw(raw, entry.size, *content)) {
            *error = i18n::text("imports.zip.inflate_failed").arg(entry.name);
            return false;
        }
    } else {
        *error = i18n::text("imports.zip.unsupported_method").arg(entry.name);
        return false;
    }
    if (content->size() != entry.size) {
        *error = i18n::text("imports.zip.size_mismatch").arg(entry.name);
        return false;
    }
    return true;
}
}

bool extractZip(const QString &archivePath, const QString &destination, QString *error,
                const ZipLimits &limits, const std::function<bool()> &cancelled)
{
    const auto stopped = [&cancelled] { return cancelled && cancelled(); };
    if (stopped()) {
        if (error) *error = i18n::text("imports.zip.canceled");
        return false;
    }
    QByteArray data;
    QList<ArchiveEntry> entries;
    if (!readArchive(archivePath, limits, &data, &entries, error)) return false;
    if (!QDir().mkpath(destination)) {
        *error = i18n::text("imports.zip.create_dir_failed").arg(destination);
        return false;
    }
    for (const auto &entry : entries) {
        if (stopped()) {
            if (error) *error = i18n::text("imports.zip.canceled");
            return false;
        }
        // 原生库等归档里的 META-INF 不进入解压目录，与旧行为保持一致。
        if (entry.name == QStringLiteral("META-INF")
            || entry.name.startsWith(QStringLiteral("META-INF/")))
            continue;
        QByteArray content;
        if (!decodeEntry(data, entry, &content, error)) return false;
        const auto path = QDir(destination).filePath(entry.name);
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
            *error = i18n::text("imports.zip.create_dir_failed").arg(QFileInfo(path).absolutePath());
            return false;
        }
        QFile output(path);
        if (!output.open(QIODevice::WriteOnly) || output.write(content) != content.size()) {
            *error = i18n::text("imports.zip.write_failed").arg(path);
            return false;
        }
    }
    return true;
}

bool listZip(const QString &archivePath, QList<ZipEntry> *entries, QString *error,
             const ZipLimits &limits)
{
    QByteArray data;
    QList<ArchiveEntry> parsed;
    if (!readArchive(archivePath, limits, &data, &parsed, error)) return false;
    if (entries) {
        entries->clear();
        for (const auto &entry : parsed) entries->append(ZipEntry{entry.name, entry.size});
    }
    return true;
}

bool readZipEntry(const QString &archivePath, const QString &entryName, QByteArray *content,
                  bool *found, QString *error, const ZipLimits &limits)
{
    if (found) *found = false;
    if (content) content->clear();
    QString localError;
    QString *target = error ? error : &localError;
    QByteArray data;
    QList<ArchiveEntry> entries;
    if (!readArchive(archivePath, limits, &data, &entries, target)) return false;
    for (const auto &entry : entries) {
        if (entry.name != entryName) continue;
        if (found) *found = true;
        QByteArray decoded;
        if (!decodeEntry(data, entry, &decoded, target)) return false;
        if (content) *content = decoded;
        return true;
    }
    // 找不到条目不是错误：由 found 区分缺条目与坏压缩包。
    return true;
}

bool listZipEntries(const QString &archivePath, QStringList *names, QString *error,
                    const ZipLimits &limits)
{
    if (names) names->clear();
    QList<ZipEntry> entries;
    if (!listZip(archivePath, &entries, error, limits)) return false;
    if (names) {
        names->reserve(entries.size());
        for (const auto &entry : entries) names->append(entry.name);
    }
    return true;
}
