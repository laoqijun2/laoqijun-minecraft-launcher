#include "componentjars.h"

#include "i18n.h"

#include <archive.h>
#include <archive_entry.h>

#include <QByteArray>
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QSaveFile>
#include <QSet>
#include <QStringDecoder>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <algorithm>
#include <memory>

#if defined(Q_OS_LINUX)
#include <langinfo.h>
#include <locale.h>
#endif

namespace components {
namespace {

constexpr int kChunkSize = 256 * 1024;
constexpr qint64 kFixedMtime = 315532800LL; // 1980-01-01T00:00:00Z，zip 能表示的最早时间
constexpr int kMaxSegmentBytes = 255;
constexpr const char *kManifestName = "META-INF/MANIFEST.MF";
constexpr const char *kLayoutVersion = "minecraft-launcher/components-client/v1";

void setError(QString *error, const QString &text)
{
    if (error) *error = text;
}

void clearError(QString *error)
{
    if (error) error->clear();
}

QString archiveError(archive *handle)
{
    const char *text = handle ? archive_error_string(handle) : nullptr;
    return text && *text ? QString::fromUtf8(text) : i18n::text("compat.jars.error.unknown");
}

struct ArchiveReadCloser {
    void operator()(archive *handle) const
    {
        if (handle) archive_read_free(handle);
    }
};
using ReaderPtr = std::unique_ptr<archive, ArchiveReadCloser>;

// libarchive 用当前线程的 locale 转换 ZIP 里的路径与 UTF-16 名称。桌面通常是 UTF-8，
// 但在 LC_ALL=C 的测试或服务环境里中文名会读取失败；这里只为本线程临时切到 UTF-8 的
// LC_CTYPE，不改变其他线程和进程的 locale（与 packarchive 的做法一致）。
#if defined(Q_OS_LINUX)
class Utf8LocaleGuard {
public:
    Utf8LocaleGuard()
    {
        const char *codeset = nl_langinfo(CODESET);
        if (codeset) {
            const QByteArray current(codeset);
            if (current.compare("UTF-8", Qt::CaseInsensitive) == 0
                || current.compare("UTF8", Qt::CaseInsensitive) == 0)
                return;
        }
        for (const char *name : {"C.UTF-8", "C.utf8", "en_US.UTF-8", "en_US.utf8"}) {
            locale_t candidate = newlocale(LC_CTYPE_MASK, name, nullptr);
            if (!candidate) continue;
            previous = uselocale(candidate);
            active = candidate;
            return;
        }
    }
    ~Utf8LocaleGuard()
    {
        if (active) {
            uselocale(previous);
            freelocale(active);
        }
    }
    Utf8LocaleGuard(const Utf8LocaleGuard &) = delete;
    Utf8LocaleGuard &operator=(const Utf8LocaleGuard &) = delete;

private:
    locale_t active = nullptr;
    locale_t previous = nullptr;
};
#else
class Utf8LocaleGuard {
public:
    Utf8LocaleGuard() = default;
};
#endif

// 读取条目的 UTF-8 路径。zip 的 Unicode 路径标志由 libarchive 处理；没有标志时
// 依次回退到本地 8 位与宽字符接口，与 packarchive 的取值顺序一致。
QString entryPath(archive_entry *entry)
{
    if (const char *utf8 = archive_entry_pathname_utf8(entry)) return QString::fromUtf8(utf8);
    if (const char *plain = archive_entry_pathname(entry)) return QString::fromLocal8Bit(plain);
    if (const wchar_t *wide = archive_entry_pathname_w(entry)) return QString::fromWCharArray(wide);
    return {};
}

bool isLowerHex64(const QString &text)
{
    if (text.size() != 64) return false;
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f'))) return false;
    }
    return true;
}

QString digestHex(const QByteArray &digest)
{
    return QString::fromLatin1(digest.toHex());
}

// 流式计算文件 SHA256；失败时 error 说明原因。
bool sha256File(const QString &path, QByteArray *digest, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, i18n::text("compat.jars.file.read_failed").arg(path, file.errorString()));
        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer(kChunkSize, Qt::Uninitialized);
    while (true) {
        const qint64 n = file.read(buffer.data(), buffer.size());
        if (n < 0) {
            setError(error, i18n::text("compat.jars.file.read_incomplete").arg(path, file.errorString()));
            return false;
        }
        if (n == 0) break;
        hash.addData(QByteArrayView(buffer.constData(), n));
    }
    if (digest) *digest = hash.result();
    return true;
}

QString jarLabel(const QString &path)
{
    const QString name = QFileInfo(path).fileName();
    return name.isEmpty() ? path : name;
}

// 同名冲突按键做 Unicode NFC + 大小写折叠：Windows/macOS 解压时 Foo.class 与 foo.class
// 会落到同一路径，因此同一 JAR 内不允许仅大小写不同的条目。
QString duplicateKey(const QString &path)
{
    return path.normalized(QString::NormalizationForm_C).toCaseFolded();
}

// 校验条目路径并返回规范化键（目录去掉末尾的 /）。只接受安全的相对路径：
// 拒绝绝对路径、盘符/冒号（Windows 数据流与跨盘）、反斜杠、`.`/`..`/空段、控制字符、
// 超长路径与 Windows 保留设备名。JAR 不会被解压到磁盘，但拒绝这些名字可避免后续
// 工具误用；目录项另由 directory 返回。
bool checkEntryName(const QString &raw, int filetype, int maxPathBytes, QString *keyOut,
                    bool *directoryOut, QString *reason)
{
    const bool declaredDir = filetype == AE_IFDIR;
    const bool declaredFile = filetype == AE_IFREG || filetype == 0;
    if (!declaredDir && !declaredFile) {
        *reason = i18n::text("compat.jars.entry.link_or_special");
        return false;
    }
    if (raw.isEmpty()) {
        *reason = i18n::text("compat.jars.entry.path_empty");
        return false;
    }
    bool directory = declaredDir;
    if (raw.endsWith(QLatin1Char('/'))) {
        if (filetype == AE_IFREG) {
            *reason = i18n::text("compat.jars.entry.trailing_slash");
            return false;
        }
        directory = true;
    }
    QString key = raw;
    if (directory && key.endsWith(QLatin1Char('/'))) key.chop(1);
    if (key.isEmpty()) {
        *reason = i18n::text("compat.jars.entry.path_empty");
        return false;
    }
    if (key.startsWith(QLatin1Char('/')) || raw.startsWith(QLatin1Char('/'))) {
        *reason = i18n::text("compat.jars.entry.absolute_path");
        return false;
    }
    if (key.toUtf8().size() > maxPathBytes) {
        *reason = i18n::text("compat.jars.entry.path_too_long");
        return false;
    }
    static const QSet<QString> reserved = [] {
        QSet<QString> set;
        for (const char *name : {"CON", "PRN", "AUX", "NUL"}) set.insert(QString::fromLatin1(name));
        for (const char *prefix : {"COM", "LPT"}) {
            for (int i = 1; i <= 9; ++i)
                set.insert(QString::fromLatin1(prefix) + QString::number(i));
        }
        return set;
    }();
    const QStringList parts = key.split(QLatin1Char('/'));
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral("..")) {
            *reason = i18n::text("compat.jars.entry.dot_or_empty_segment");
            return false;
        }
        if (part.toUtf8().size() > kMaxSegmentBytes) {
            *reason = i18n::text("compat.jars.entry.segment_too_long");
            return false;
        }
        for (const QChar ch : part) {
            const ushort u = ch.unicode();
            if (u < 0x20 || u == 0x7f) {
                *reason = i18n::text("compat.jars.entry.control_char");
                return false;
            }
            if (ch == QLatin1Char('\\') || ch == QLatin1Char(':')) {
                *reason = i18n::text("compat.jars.entry.backslash_or_colon");
                return false;
            }
        }
        const QString stem = part.section(QLatin1Char('.'), 0, 0).trimmed().toUpper();
        if (reserved.contains(stem)) {
            *reason = i18n::text("compat.jars.entry.windows_reserved_name");
            return false;
        }
    }
    if (keyOut) *keyOut = key;
    if (directoryOut) *directoryOut = directory;
    return true;
}

// 扫描过程中记录已见条目：精确重复、仅大小写不同的同名冲突，以及文件与目录同名
// （如普通文件 `a` 与 `a/b`）。同一 JAR 内出现任一情况都拒绝，避免覆盖顺序产生歧义。
struct SeenNames {
    QSet<QString> exact;
    QSet<QString> lowered;
    QSet<QString> fileLowered;
    QSet<QString> impliedLowered; // 已出现条目隐含的父目录（小写键）

    bool add(const QString &key, bool directory, QString *reason)
    {
        const QString low = duplicateKey(key);
        if (exact.contains(key)) {
            *reason = i18n::text("compat.jars.entry.duplicate").arg(key);
            return false;
        }
        if (lowered.contains(low)) {
            *reason = i18n::text("compat.jars.entry.case_only_conflict").arg(key);
            return false;
        }
        const QStringList parts = key.split(QLatin1Char('/'));
        QString prefix;
        for (int i = 0; i + 1 < parts.size(); ++i) {
            if (!prefix.isEmpty()) prefix += QLatin1Char('/');
            prefix += parts.at(i);
            if (fileLowered.contains(duplicateKey(prefix))) {
                *reason = i18n::text("compat.jars.entry.file_directory_conflict").arg(prefix);
                return false;
            }
        }
        if (!directory && impliedLowered.contains(low)) {
            *reason = i18n::text("compat.jars.entry.file_directory_conflict").arg(key);
            return false;
        }
        exact.insert(key);
        lowered.insert(low);
        if (!directory) fileLowered.insert(low);
        prefix.clear();
        for (int i = 0; i + 1 < parts.size(); ++i) {
            if (!prefix.isEmpty()) prefix += QLatin1Char('/');
            prefix += parts.at(i);
            impliedLowered.insert(duplicateKey(prefix));
        }
        return true;
    }
};

struct ScannedEntry {
    QString name; // 普通文件的规范化相对路径
    qint64 size = 0;
};

struct ScanResult {
    QList<ScannedEntry> entries; // 普通文件（不含目录项与 MANIFEST.MF），保持包内顺序
    QByteArray manifest;        // META-INF/MANIFEST.MF 原始字节（若有）
    bool hasManifest = false;
};

enum class ScanPurpose {
    Validate, // 读取全部条目并校验 CRC / 实际大小 / 清单格式（导入时使用）
    Index     // 只校验头部信息并读取 MANIFEST.MF，数据留到合成时按需读取
};

bool scanArchive(const QString &path, const JarLimits &limits, ScanPurpose purpose, ScanResult *result,
                 QString *error, const std::function<bool()> &cancelled);

// ---- MANIFEST.MF 解析、合并与重写 ----

struct ManifestAttr {
    QString name;
    QString value;
};

// 解析主节（第一个空行之前）。逐行按 JAR 规范处理 CRLF/LF/CR 与以单个空格开头的续行；
// 丢弃会因合并而失效的签名摘要属性（*Digest*、Signature-Version）与后续命名节。
bool parseManifestMain(const QByteArray &data, QList<ManifestAttr> *attrs, QString *error)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString text = decoder.decode(data);
    if (decoder.hasError()) {
        *error = i18n::text("compat.jars.manifest.invalid_utf8");
        return false;
    }
    QStringList lines;
    QString current;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\r')) {
            if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('\n')) ++i;
            lines.append(current);
            current.clear();
        } else if (ch == QLatin1Char('\n')) {
            lines.append(current);
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (!current.isEmpty()) lines.append(current);

    QString pendingName;
    QString pendingValue;
    bool havePending = false;
    auto flush = [&]() {
        if (!havePending) return;
        havePending = false;
        const QString low = pendingName.toLower();
        if (low.contains(QStringLiteral("digest")) || low == QStringLiteral("signature-version"))
            return;
        attrs->append({pendingName, pendingValue});
    };
    for (const QString &line : lines) {
        if (line.isEmpty()) break; // 主节结束；后续命名节不含必要主信息，丢弃
        if (line.startsWith(QLatin1Char(' '))) {
            if (!havePending) {
                *error = i18n::text("compat.jars.manifest.continuation_without_attribute");
                return false;
            }
            pendingValue += line.mid(1);
            continue;
        }
        flush();
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0) {
            *error = i18n::text("compat.jars.manifest.missing_colon");
            return false;
        }
        const QString name = line.left(colon);
        if (name != name.trimmed() || name.isEmpty()) {
            *error = i18n::text("compat.jars.manifest.invalid_name");
            return false;
        }
        for (const QChar ch : name) {
            if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f) {
                *error = i18n::text("compat.jars.manifest.name_space_or_control");
                return false;
            }
        }
        QString value = line.mid(colon + 1);
        if (value.startsWith(QLatin1Char(' '))) value.remove(0, 1);
        pendingName = name;
        pendingValue = value;
        havePending = true;
    }
    flush();
    return true;
}

// 后一个来源的主属性覆盖前一个，未出现的属性保留；属性名大小写不敏感。
void mergeManifest(QList<ManifestAttr> *merged, QHash<QString, int> *positions,
                   const QList<ManifestAttr> &incoming)
{
    for (const ManifestAttr &attr : incoming) {
        const QString low = attr.name.toLower();
        const auto it = positions->constFind(low);
        if (it != positions->constEnd()) {
            (*merged)[it.value()].value = attr.value;
        } else {
            positions->insert(low, merged->size());
            merged->append(attr);
        }
    }
}

// 保证 Manifest-Version 位于第一条；没有时补 1.0。
QList<ManifestAttr> finalizeManifest(const QList<ManifestAttr> &attrs)
{
    QList<ManifestAttr> result = attrs;
    int versionIndex = -1;
    for (int i = 0; i < result.size(); ++i) {
        if (result.at(i).name.compare(QStringLiteral("Manifest-Version"), Qt::CaseInsensitive) == 0) {
            versionIndex = i;
            break;
        }
    }
    if (versionIndex < 0) {
        result.prepend({QStringLiteral("Manifest-Version"), QStringLiteral("1.0")});
    } else if (versionIndex != 0) {
        result.prepend(result.takeAt(versionIndex));
    }
    return result;
}

// 按 72 字节折行（续行以一个空格开头），UTF-8 多字节字符不拆开；行尾用 CRLF，
// 主节以空行结束。
QByteArray formatManifest(const QList<ManifestAttr> &attrs)
{
    QByteArray out;
    for (const ManifestAttr &attr : attrs) {
        const QByteArray line = attr.name.toUtf8() + QByteArrayLiteral(": ") + attr.value.toUtf8();
        int pos = 0;
        bool first = true;
        while (pos < line.size()) {
            const int capacity = first ? 72 : 71;
            int chunk = qMin(capacity, int(line.size()) - pos);
            while (chunk > 1 && pos + chunk < line.size()
                   && (static_cast<unsigned char>(line.at(pos + chunk)) & 0xC0) == 0x80)
                --chunk;
            if (!first) out.append(' ');
            out.append(line.constData() + pos, chunk);
            out.append("\r\n", 2);
            pos += chunk;
            first = false;
        }
    }
    out.append("\r\n", 2);
    return out;
}

// ---- 归档扫描 ----

bool openArchiveReader(archive *reader, const QString &path)
{
#if defined(Q_OS_WIN)
    return archive_read_open_filename_w(reader, path.toStdWString().c_str(), kChunkSize) == ARCHIVE_OK;
#else
    const QByteArray encoded = QFile::encodeName(path);
    return archive_read_open_filename(reader, encoded.constData(), kChunkSize) == ARCHIVE_OK;
#endif
}

quint16 readLe16(const QByteArray &data, qsizetype offset)
{
    return quint16(static_cast<quint8>(data.at(offset)))
           | (quint16(static_cast<quint8>(data.at(offset + 1))) << 8);
}

quint32 readLe32(const QByteArray &data, qsizetype offset)
{
    return quint32(static_cast<quint8>(data.at(offset)))
           | (quint32(static_cast<quint8>(data.at(offset + 1))) << 8)
           | (quint32(static_cast<quint8>(data.at(offset + 2))) << 16)
           | (quint32(static_cast<quint8>(data.at(offset + 3))) << 24);
}

// ZIP 以文件末尾的 EOCD（中央目录结束记录）为准。缺少它时 libarchive 会退回流式扫描
// 本地文件头，从而接受只被截掉结尾的坏包；而 Java 的 JarFile 会拒绝这种文件。这里先
// 确认 EOCD 存在、注释长度与文件末尾吻合、中央目录落在文件内并以正确的签名开头；
// 其余条目结构、CRC 与解压大小仍交给 libarchive 逐项校验。
bool hasZipEndRecord(const QString &path, qint64 fileSize, QString *error)
{
    auto fail = [&]() {
        setError(error, i18n::text("compat.jars.zip.missing_end_record")
                              .arg(jarLabel(path)));
        return false;
    };
    if (fileSize < 22) return fail();
    const qint64 tailSize = qMin<qint64>(fileSize, 22 + 65535);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, i18n::text("compat.jars.jar.read_failed").arg(jarLabel(path), file.errorString()));
        return false;
    }
    if (!file.seek(fileSize - tailSize)) return fail();
    const QByteArray tail = file.read(tailSize);
    if (tail.size() != tailSize) {
        setError(error, i18n::text("compat.jars.jar.read_incomplete").arg(jarLabel(path), file.errorString()));
        return false;
    }
    for (qsizetype pos = tail.size() - 22; pos >= 0; --pos) {
        if (tail.at(pos) != 'P' || tail.at(pos + 1) != 'K' || tail.at(pos + 2) != 5
            || tail.at(pos + 3) != 6)
            continue;
        const quint16 commentLength = readLe16(tail, pos + 20);
        if (pos + 22 + commentLength != tail.size()) continue;
        const quint16 entries = readLe16(tail, pos + 10);
        const quint32 cdSize = readLe32(tail, pos + 12);
        const quint32 cdOffset = readLe32(tail, pos + 16);
        const bool zip64 = entries == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu;
        if (!zip64 && entries > 0) {
            if (quint64(cdOffset) + quint64(cdSize) > quint64(fileSize)) return fail();
            if (cdOffset + 4 > quint32(fileSize)) return fail();
            if (!file.seek(qint64(cdOffset))) return fail();
            const QByteArray signature = file.read(4);
            if (signature.size() != 4 || readLe32(signature, 0) != 0x02014b50u) return fail();
        }
        return true;
    }
    return fail();
}

bool scanArchive(const QString &path, const JarLimits &limits, ScanPurpose purpose, ScanResult *result,
                 QString *error, const std::function<bool()> &cancelled)
{
    const QString label = jarLabel(path);
    const QFileInfo info(path);
    if (!info.isFile()) {
        setError(error, i18n::text("compat.jars.jar.not_found").arg(path));
        return false;
    }
    if (info.size() > limits.maxArchiveBytes) {
        setError(error, i18n::text("compat.jars.jar.too_large")
                              .arg(label).arg(info.size()).arg(limits.maxArchiveBytes));
        return false;
    }
    if (!hasZipEndRecord(path, info.size(), error)) return false;
    Utf8LocaleGuard locale;
    ReaderPtr reader(archive_read_new());
    if (!reader) {
        setError(error, i18n::text("compat.jars.jar.reader_init_failed"));
        return false;
    }
    archive_read_support_filter_all(reader.get());
    archive_read_support_format_zip(reader.get());
    if (!openArchiveReader(reader.get(), path)) {
        setError(error, i18n::text("compat.jars.zip.invalid_or_unreadable")
                              .arg(label, archiveError(reader.get())));
        return false;
    }

    ScanResult local;
    ScanResult *out = result ? result : &local;
    if (result) *result = ScanResult();
    SeenNames seen;
    bool formatChecked = false;
    int entryCount = 0;
    qint64 totalDeclared = 0;
    qint64 totalActual = 0;
    QByteArray buffer(kChunkSize, Qt::Uninitialized);
    archive_entry *entry = nullptr;

    while (true) {
        if (cancelled && cancelled()) {
            setError(error, i18n::text("compat.jars.cancelled"));
            return false;
        }
        const int rc = archive_read_next_header(reader.get(), &entry);
        if (rc == ARCHIVE_EOF) break;
        if (rc != ARCHIVE_OK) {
            if (!formatChecked)
                setError(error, i18n::text("compat.jars.zip.invalid").arg(label));
            else
                setError(error, i18n::text("compat.jars.jar.corrupt_or_unreadable")
                                      .arg(label, archiveError(reader.get())));
            return false;
        }
        if (!formatChecked) {
            formatChecked = true;
            const int base = archive_format(reader.get()) & ARCHIVE_FORMAT_BASE_MASK;
            if (base != ARCHIVE_FORMAT_ZIP) {
                setError(error, i18n::text("compat.jars.zip.invalid_with_path").arg(label));
                return false;
            }
            if (archive_filter_count(reader.get()) > 0
                && archive_filter_code(reader.get(), 0) != ARCHIVE_FILTER_NONE) {
                setError(error, i18n::text("compat.jars.jar.must_be_stored_zip").arg(label));
                return false;
            }
        }
        ++entryCount;
        if (entryCount > limits.maxEntries) {
            setError(error, i18n::text("compat.jars.jar.too_many_entries").arg(label).arg(limits.maxEntries));
            return false;
        }
        const QString rawName = entryPath(entry);
        const QString display = rawName.isEmpty() ? i18n::text("compat.jars.empty_label") : rawName;
        const auto filetype = archive_entry_filetype(entry);
        if (archive_entry_symlink(entry) != nullptr || archive_entry_hardlink(entry) != nullptr
            || filetype == AE_IFLNK) {
            setError(error, i18n::text("compat.jars.jar.link_entry_rejected").arg(label, display));
            return false;
        }
        if (filetype != AE_IFREG && filetype != AE_IFDIR && filetype != 0) {
            setError(error, i18n::text("compat.jars.jar.special_entry_rejected").arg(label, display));
            return false;
        }
        QString key;
        bool directory = false;
        QString reason;
        if (!checkEntryName(rawName, int(filetype), limits.maxPathBytes, &key, &directory, &reason)) {
            setError(error, i18n::text("compat.jars.jar.unsafe_entry")
                                  .arg(label, reason, display));
            return false;
        }
        if (!seen.add(key, directory, &reason)) {
            setError(error, i18n::text("compat.jars.jar.entry_conflict")
                                  .arg(label, reason, display));
            return false;
        }
        if (directory) {
            if (archive_read_data_skip(reader.get()) != ARCHIVE_OK) {
                setError(error, i18n::text("compat.jars.jar.corrupt_or_unreadable")
                                      .arg(label, archiveError(reader.get())));
                return false;
            }
            continue;
        }
        if (!archive_entry_size_is_set(entry)) {
            setError(error, i18n::text("compat.jars.jar.entry_size_unknown").arg(label, display));
            return false;
        }
        const qint64 declared = archive_entry_size(entry);
        if (declared < 0 || declared > limits.maxEntryBytes) {
            setError(error, i18n::text("compat.jars.jar.entry_too_large")
                                  .arg(label).arg(declared).arg(limits.maxEntryBytes));
            return false;
        }
        totalDeclared += declared;
        if (totalDeclared > limits.maxTotalBytes) {
            setError(error, i18n::text("compat.jars.jar.total_too_large")
                                  .arg(label).arg(limits.maxTotalBytes));
            return false;
        }
        const bool isManifest = key == QLatin1String(kManifestName);
        if (isManifest && declared > limits.maxManifestBytes) {
            setError(error, i18n::text("compat.jars.jar.manifest_too_large")
                                  .arg(label).arg(declared).arg(limits.maxManifestBytes));
            return false;
        }
        if (purpose == ScanPurpose::Index && !isManifest) {
            if (archive_read_data_skip(reader.get()) != ARCHIVE_OK) {
                setError(error, i18n::text("compat.jars.jar.corrupt_or_unreadable")
                                      .arg(label, archiveError(reader.get())));
                return false;
            }
            out->entries.append({key, declared});
            continue;
        }
        QByteArray manifestData;
        qint64 actual = 0;
        while (true) {
            if (cancelled && cancelled()) {
                setError(error, i18n::text("compat.jars.cancelled"));
                return false;
            }
            const la_ssize_t n = archive_read_data(reader.get(), buffer.data(), buffer.size());
            if (n == 0) break;
            if (n < 0) {
                setError(error, i18n::text("compat.jars.jar.corrupt_or_unreadable")
                                      .arg(label, archiveError(reader.get())));
                return false;
            }
            actual += n;
            totalActual += n;
            if (actual > limits.maxEntryBytes) {
                setError(error, i18n::text("compat.jars.jar.entry_actual_too_large")
                                      .arg(label, display).arg(limits.maxEntryBytes));
                return false;
            }
            if (totalActual > limits.maxTotalBytes) {
                setError(error, i18n::text("compat.jars.jar.total_too_large")
                                      .arg(label).arg(limits.maxTotalBytes));
                return false;
            }
            if (isManifest) {
                if (manifestData.size() + n > limits.maxManifestBytes) {
                    setError(error, i18n::text("compat.jars.jar.manifest_actual_too_large")
                                          .arg(label).arg(limits.maxManifestBytes));
                    return false;
                }
                manifestData.append(buffer.constData(), int(n));
            }
        }
        if (actual != declared) {
            setError(error, i18n::text("compat.jars.jar.entry_size_mismatch")
                                  .arg(label, display).arg(declared).arg(actual));
            return false;
        }
        if (isManifest) {
            out->hasManifest = true;
            out->manifest = manifestData;
            if (purpose == ScanPurpose::Validate) {
                QList<ManifestAttr> parsed;
                QString why;
                if (!parseManifestMain(manifestData, &parsed, &why)) {
                    setError(error, i18n::text("compat.jars.jar.manifest_invalid").arg(label, why));
                    return false;
                }
            }
            continue;
        }
        if (purpose == ScanPurpose::Index) out->entries.append({key, declared});
    }

    if (!formatChecked) {
        const int base = archive_format(reader.get()) & ARCHIVE_FORMAT_BASE_MASK;
        if (base != ARCHIVE_FORMAT_ZIP) {
            setError(error, i18n::text("compat.jars.zip.invalid").arg(label));
            return false;
        }
    }
    return true;
}

// ---- 写入合成后的客户端 JAR ----

int saveOpen(struct archive *, void *client)
{
    auto *file = static_cast<QSaveFile *>(client);
    return file && file->isOpen() ? ARCHIVE_OK : ARCHIVE_FATAL;
}

la_ssize_t saveWrite(struct archive *, void *client, const void *buffer, size_t length)
{
    auto *file = static_cast<QSaveFile *>(client);
    if (!file) return -1;
    const qint64 written = file->write(static_cast<const char *>(buffer), qint64(length));
    return written < 0 ? la_ssize_t(-1) : la_ssize_t(written);
}

int saveClose(struct archive *, void *client)
{
    auto *file = static_cast<QSaveFile *>(client);
    return file && file->flush() ? ARCHIVE_OK : ARCHIVE_FATAL;
}

bool writeEntryHeader(archive *writer, const QString &name, qint64 size, QString *error)
{
    archive_entry *entry = archive_entry_new();
    if (!entry) {
        *error = i18n::text("compat.jars.jar.write_out_of_memory");
        return false;
    }
    const QByteArray nameUtf8 = name.toUtf8();
    archive_entry_set_pathname_utf8(entry, nameUtf8.constData());
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    archive_entry_set_size(entry, size);
    archive_entry_set_mtime(entry, time_t(kFixedMtime), 0);
    const int rc = archive_write_header(writer, entry);
    archive_entry_free(entry);
    if (rc != ARCHIVE_OK) {
        *error = i18n::text("compat.jars.jar.write_entry_failed").arg(name, archiveError(writer));
        return false;
    }
    return true;
}

// META-INF 下直接存放的签名文件与合并后必然过期的索引；不进入合成结果。
// 子目录（如 META-INF/services、META-INF/versions）里的同名文件不受影响。
bool isDroppedOnMerge(const QString &name)
{
    const QString upper = name.toUpper();
    if (upper == QLatin1String("META-INF/INDEX.LIST")) return true;
    if (!upper.startsWith(QLatin1String("META-INF/"))) return false;
    const QString rest = upper.mid(int(qstrlen("META-INF/")));
    if (rest.contains(QLatin1Char('/'))) return false;
    if (rest == QLatin1String("MANIFEST.MF")) return false;
    return rest.endsWith(QLatin1String(".SF")) || rest.endsWith(QLatin1String(".DSA"))
        || rest.endsWith(QLatin1String(".RSA")) || rest.endsWith(QLatin1String(".EC"))
        || rest.endsWith(QLatin1String(".SIG")) || rest.startsWith(QLatin1String("SIG-"));
}

// ---- 受管缓存边界 ----
//
// 组件缓存只允许落在 <instanceDir>/.launcher/components/{blobs,clients} 下。逐段
// 拒绝符号链接与非目录，创建后还要核对规范路径与实例规范路径下的同一目录一致，
// 因此 .launcher、components、blobs、clients 任一段被换成指向实例外的链接时都不会
// 越界读取、写入或删除；缓存文件本身必须是普通文件，绝不跟随链接。
const QString kBlobsRel = QStringLiteral(".launcher/components/blobs");
const QString kClientsRel = QStringLiteral(".launcher/components/clients");

bool samePath(const QString &a, const QString &b)
{
    if (a.size() == 0 || b.size() == 0) return false;
#if defined(Q_OS_WIN)
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif
}

// 按需创建并校验受管缓存目录 relative 仍在实例内。成功时 directory 为清理后的
// 绝对路径；canonical 为规范路径（目录尚不存在时为空串）。任何已存在的受管路径段
// 若是符号链接或不是目录都直接拒绝，绝不删除或跟随。
bool managedDirectory(const QString &instanceDir, const QString &relative, bool create,
                      QString *directory, QString *canonical, QString *error)
{
    if (instanceDir.size() == 0) {
        setError(error, i18n::text("compat.jars.cache.instance_dir_empty"));
        return false;
    }
    QString root = QDir::cleanPath(QFileInfo(instanceDir).absoluteFilePath());
    if (root.size() == 0) {
        setError(error, i18n::text("compat.jars.cache.instance_dir_invalid"));
        return false;
    }
    const QStringList parts = relative.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() == 0) {
        setError(error, i18n::text("compat.jars.cache.managed_path_invalid"));
        return false;
    }
    for (const QString &part : parts) {
        if (part == QLatin1String(".") || part == QLatin1String("..")) {
            setError(error, i18n::text("compat.jars.cache.managed_path_invalid"));
            return false;
        }
    }
    QString current = root;
    for (const QString &part : parts) {
        current += QLatin1Char('/') + part;
        const QFileInfo info(current);
        if (info.isSymLink()) {
            setError(error, i18n::text("compat.jars.cache.managed_path_symlink").arg(current));
            return false;
        }
        if (info.exists() && !info.isDir()) {
            setError(error, i18n::text("compat.jars.cache.managed_path_not_directory").arg(current));
            return false;
        }
        if (info.exists()) continue;
        if (!create) continue;
        if (!QDir().mkpath(current)) {
            setError(error, i18n::text("compat.jars.cache.create_dir_failed").arg(current));
            return false;
        }
        const QFileInfo created(current);
        if (created.isSymLink() || !created.isDir()) {
            setError(error, i18n::text("compat.jars.cache.create_dir_unsafe").arg(current));
            return false;
        }
    }
    // 核对规范路径：实例根目录已存在时，每一段已存在的受管目录都必须正好落在实例
    // 规范路径之下，不能经由挂载点、替换链接等跑到别处。
    const QFileInfo rootInfo(root);
    QString rootCanonical;
    if (rootInfo.exists() || rootInfo.isSymLink()) {
        if (rootInfo.isSymLink() && !rootInfo.isDir()) {
            setError(error, i18n::text("compat.jars.cache.instance_dir_unusable").arg(root));
            return false;
        }
        if (!rootInfo.isDir()) {
            setError(error, i18n::text("compat.jars.cache.instance_dir_unusable").arg(root));
            return false;
        }
        rootCanonical = rootInfo.canonicalFilePath();
        if (rootCanonical.size() == 0) {
            setError(error, i18n::text("compat.jars.cache.instance_dir_unusable").arg(root));
            return false;
        }
    }
    QString currentCanonical;
    if (rootCanonical.size() > 0) {
        QString prefix = root;
        QString expected = rootCanonical;
        for (const QString &part : parts) {
            prefix += QLatin1Char('/') + part;
            expected += QLatin1Char('/') + part;
            const QFileInfo info(prefix);
            if (!info.exists() && !info.isSymLink()) continue;
            if (info.isSymLink() || !info.isDir()) {
                setError(error, i18n::text("compat.jars.cache.managed_path_untrusted").arg(prefix));
                return false;
            }
            const QString real = info.canonicalFilePath();
            if (real.size() == 0 || !samePath(real, expected)) {
                setError(error, i18n::text("compat.jars.cache.managed_path_outside").arg(prefix));
                return false;
            }
            currentCanonical = real;
        }
    }
    if (directory) *directory = current;
    if (canonical) *canonical = currentCanonical;
    return true;
}

// 核对缓存文件是否落在受管目录内且是普通文件（不是符号链接）；成功时返回规范路径。
// 缓存文件不存在、是链接、不是普通文件或规范路径与预期不符都返回 false，由调用方决定
// 是拒绝使用还是重建。
bool managedRegularFile(const QString &dirAbs, const QString &dirCanonical, const QString &fileName,
                        QString *canonicalOut, bool *isSymlinkOut = nullptr)
{
    const QFileInfo info(dirAbs + QLatin1Char('/') + fileName);
    if (isSymlinkOut) *isSymlinkOut = info.isSymLink();
    if (info.isSymLink() || !info.exists() || !info.isFile()) return false;
    if (dirCanonical.size() == 0) return false;
    const QString real = info.canonicalFilePath();
    if (real.size() == 0 || !samePath(real, dirCanonical + QLatin1Char('/') + fileName)) return false;
    if (canonicalOut) *canonicalOut = real;
    return true;
}

// importArtifact 的来源：只接受本机普通文件。允许本机 file:// URL（主机为空或
// localhost、不带查询串与片段）；拒绝远程 URL、目录、符号链接与其他特殊文件。
bool resolveSourceFile(const QString &rawPath, QString *resolved, QString *error)
{
    if (rawPath.size() == 0) {
        setError(error, i18n::text("compat.jars.import.no_source"));
        return false;
    }
    QString path = rawPath;
    const QUrl url(rawPath);
    const QString scheme = url.scheme();
    if (url.isValid() && scheme.size() > 1
        && (scheme.compare(QStringLiteral("file"), Qt::CaseInsensitive) == 0
            || rawPath.contains(QStringLiteral("://")))) {
        const QString host = url.host();
        const bool localHost = host.size() == 0
            || host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
        if (!url.isLocalFile() || !localHost || url.hasQuery() || url.hasFragment()) {
            setError(error, i18n::text("compat.jars.import.local_regular_only").arg(rawPath));
            return false;
        }
        path = QDir::fromNativeSeparators(url.toLocalFile());
        if (path.size() == 0) {
            setError(error, i18n::text("compat.jars.import.local_regular_only").arg(rawPath));
            return false;
        }
    }
    const QFileInfo info(path);
    if (info.isSymLink()) {
        setError(error, i18n::text("compat.jars.import.no_symlink").arg(rawPath));
        return false;
    }
    if (!info.exists() || !info.isFile()) {
        setError(error, i18n::text("compat.jars.jar.not_found").arg(path));
        return false;
    }
    if (resolved) *resolved = info.absoluteFilePath();
    return true;
}

// 从实例缓存取出组件，并核对内容与哈希一致；缺失、符号链接、路径越界或不一致都拒绝使用。
bool verifiedArtifact(const QString &instanceDir, const QString &hash, const QString &role,
                      QString *path, QByteArray *digest, QString *error)
{
    if (!isLowerHex64(hash)) {
        setError(error, i18n::text("compat.jars.artifact.invalid_hash").arg(role, hash));
        return false;
    }
    const QString artifact = artifactPath(instanceDir, hash);
    if (artifact.size() == 0) {
        setError(error, i18n::text("compat.jars.artifact.invalid_path").arg(role));
        return false;
    }
    QString blobsDir;
    QString blobsCanonical;
    QString boundaryError;
    if (!managedDirectory(instanceDir, kBlobsRel, false, &blobsDir, &blobsCanonical, &boundaryError)) {
        setError(error, i18n::text("compat.jars.artifact.unavailable").arg(role, boundaryError));
        return false;
    }
    const QFileInfo info(artifact);
    if (info.isSymLink()) {
        setError(error, i18n::text("compat.jars.artifact.symlink").arg(role, hash));
        return false;
    }
    if (!info.exists() || !info.isFile()) {
        setError(error, i18n::text("compat.jars.artifact.missing").arg(role, hash));
        return false;
    }
    const QString real = info.canonicalFilePath();
    if (blobsCanonical.size() == 0 || real.size() == 0
        || !samePath(real, blobsCanonical + QLatin1Char('/') + hash + QStringLiteral(".jar"))) {
        setError(error, i18n::text("compat.jars.artifact.outside_instance").arg(role, hash));
        return false;
    }
    QByteArray actual;
    if (!sha256File(real, &actual, error)) return false;
    if (digestHex(actual) != hash) {
        setError(error, i18n::text("compat.jars.artifact.corrupted")
                              .arg(role, hash));
        return false;
    }
    if (path) *path = artifact;
    if (digest) *digest = actual;
    return true;
}

struct FinalRef {
    int source = 0;
    qint64 size = 0;
};

} // namespace

QString artifactPath(const QString &instanceDir, const QString &hash)
{
    if (instanceDir.isEmpty() || !isLowerHex64(hash)) return {};
    return QDir(instanceDir).filePath(QStringLiteral(".launcher/components/blobs/") + hash
                                      + QStringLiteral(".jar"));
}

bool hasCoreChange(const Plan &plan)
{
    if (plan.replacementEnabled && !plan.replacement.isEmpty()) return true;
    for (const Patch &patch : plan.patches) {
        if (patch.enabled && !patch.hash.isEmpty()) return true;
    }
    return false;
}

bool importArtifact(const QString &instanceDir, const QString &path, QString *hash, QString *error,
                    const JarLimits &limits)
{
    if (hash) hash->clear();
    clearError(error);
    auto fail = [&](const QString &message) {
        setError(error, message);
        return false;
    };
    if (instanceDir.size() == 0) return fail(i18n::text("compat.jars.import.instance_dir_empty"));
    QString sourcePath;
    if (!resolveSourceFile(path, &sourcePath, error)) return false;

    // 先完整校验内容，再导入；校验失败不写出任何缓存文件。
    ScanResult scan;
    if (!scanArchive(sourcePath, limits, ScanPurpose::Validate, &scan, error, {})) return false;

    QByteArray digest;
    if (!sha256File(sourcePath, &digest, error)) return false;
    const QString hex = digestHex(digest);
    if (!isLowerHex64(hex)) return fail(i18n::text("compat.jars.import.hash_failed"));

    // 受管缓存目录必须在实例内且不含符号链接；内容校验通过后才创建。
    QString blobsDir;
    QString blobsCanonical;
    if (!managedDirectory(instanceDir, kBlobsRel, true, &blobsDir, &blobsCanonical, error)) return false;
    const QString artifact = blobsDir + QLatin1Char('/') + hex + QStringLiteral(".jar");
    const QString expectedCanonical = blobsCanonical + QLatin1Char('/') + hex + QStringLiteral(".jar");

    // 缓存条目本身若是符号链接（可能指向实例外的原文件）：只删除链接入口，绝不写入
    // 或删除链接目标；随后按内容原子写回普通文件，把可信来源恢复为受管缓存。
    const QFileInfo entry(artifact);
    if (entry.isSymLink()) {
        if (!QFile::remove(artifact))
            return fail(i18n::text("compat.jars.import.remove_symlink_failed").arg(artifact));
    } else if (entry.exists() && !entry.isFile()) {
        return fail(i18n::text("compat.jars.import.cache_path_occupied").arg(artifact));
    }

    // 已存在且是普通文件、内容一致：直接复用（来源仍会先经过完整校验）。
    const QFileInfo existingInfo(artifact);
    if (!existingInfo.isSymLink() && existingInfo.isFile()) {
        QByteArray existing;
        if (sha256File(artifact, &existing, nullptr) && existing == digest) {
            if (hash) *hash = hex;
            return true;
        }
        // 内容与哈希不一致的损坏缓存：继续走原子覆盖。
    }

    QSaveFile output(artifact);
    if (!output.open(QIODevice::WriteOnly))
        return fail(i18n::text("compat.jars.import.write_cache_failed").arg(artifact, output.errorString()));
    QFile input(sourcePath);
    if (!input.open(QIODevice::ReadOnly)) {
        output.cancelWriting();
        return fail(i18n::text("compat.jars.jar.read_failed").arg(sourcePath, input.errorString()));
    }
    QCryptographicHash copiedHash(QCryptographicHash::Sha256);
    QByteArray buffer(kChunkSize, Qt::Uninitialized);
    qint64 copied = 0;
    while (true) {
        const qint64 n = input.read(buffer.data(), buffer.size());
        if (n < 0) {
            output.cancelWriting();
            return fail(i18n::text("compat.jars.jar.read_incomplete").arg(sourcePath, input.errorString()));
        }
        if (n == 0) break;
        copied += n;
        if (copied > limits.maxArchiveBytes) {
            output.cancelWriting();
            return fail(i18n::text("compat.jars.import.jar_too_large").arg(limits.maxArchiveBytes));
        }
        copiedHash.addData(QByteArrayView(buffer.constData(), n));
        if (output.write(buffer.constData(), n) != n) {
            output.cancelWriting();
            return fail(i18n::text("compat.jars.import.write_cache_incomplete").arg(artifact, output.errorString()));
        }
    }
    if (copiedHash.result() != digest) {
        output.cancelWriting();
        return fail(i18n::text("compat.jars.import.source_changed"));
    }

    // 提交前再次核对受管目录边界：目录在写入期间被换成符号链接或目标被非普通文件
    // 占用时取消，不把缓存写到实例外，也不覆盖非普通文件。
    QString stillDir;
    QString stillCanonical;
    QString boundaryError;
    if (!managedDirectory(instanceDir, kBlobsRel, false, &stillDir, &stillCanonical, &boundaryError)) {
        output.cancelWriting();
        return fail(boundaryError);
    }
    const QFileInfo beforeCommit(artifact);
    if (!samePath(stillDir, blobsDir) || !samePath(stillCanonical, blobsCanonical)
        || beforeCommit.isSymLink() || (beforeCommit.exists() && !beforeCommit.isFile())) {
        output.cancelWriting();
        return fail(i18n::text("compat.jars.import.cache_path_changed").arg(artifact));
    }
    if (!output.commit())
        return fail(i18n::text("compat.jars.import.save_cache_failed").arg(artifact, output.errorString()));
    const QFileInfo saved(artifact);
    if (saved.isSymLink() || !saved.isFile()
        || !samePath(saved.canonicalFilePath(), expectedCanonical))
        return fail(i18n::text("compat.jars.import.cache_verify_failed").arg(artifact));
    if (hash) *hash = hex;
    return true;
}

bool prepareClient(const Plan &plan, const QString &instanceDir, const QString &baseJar,
                   QString *clientJar, QString *error, const std::function<bool()> &cancelled,
                   const JarLimits &limits)
{
    if (clientJar) clientJar->clear();
    clearError(error);
    auto fail = [&](const QString &message) {
        setError(error, message);
        return false;
    };
    auto isCancelled = [&]() { return cancelled && cancelled(); };
    if (isCancelled()) return fail(i18n::text("compat.jars.cancelled"));
    if (instanceDir.isEmpty()) return fail(i18n::text("compat.jars.client.instance_dir_empty"));

    const bool useReplacement = plan.replacementEnabled && !plan.replacement.isEmpty();
    QList<Patch> activePatches;
    for (const Patch &patch : plan.patches) {
        if (!patch.enabled || patch.hash.isEmpty()) continue;
        activePatches.append(patch);
    }

    if (!useReplacement && activePatches.isEmpty()) {
        // 没有核心变更：直接使用共享的原版客户端 JAR，不复制、不写入缓存。
        if (baseJar.isEmpty()) return fail(i18n::text("compat.jars.client.no_base_jar"));
        if (!QFileInfo(baseJar).isFile())
            return fail(i18n::text("compat.jars.client.base_jar_not_found").arg(baseJar));
        if (clientJar) *clientJar = baseJar;
        return true;
    }

    QString replacementPath;
    if (useReplacement) {
        if (!verifiedArtifact(instanceDir, plan.replacement, i18n::text("compat.jars.client.role_replacement"),
                              &replacementPath, nullptr, error))
            return false;
    }

    if (activePatches.isEmpty()) {
        // 只有替换、没有补丁：字节保持不变（原有签名仍然有效），直接复用替换缓存。
        ScanResult scan;
        if (!scanArchive(replacementPath, limits, ScanPurpose::Validate, &scan, error, cancelled))
            return false;
        if (clientJar) *clientJar = replacementPath;
        return true;
    }

    // 确定基底：启用的替换优先，否则是共享的原版客户端 JAR。
    QString basePath;
    QByteArray baseDigest;
    if (useReplacement) {
        basePath = replacementPath;
        if (!verifiedArtifact(instanceDir, plan.replacement, i18n::text("compat.jars.client.role_replacement"), nullptr,
                              &baseDigest, error))
            return false;
    } else {
        if (baseJar.isEmpty()) return fail(i18n::text("compat.jars.client.no_base_jar"));
        if (!QFileInfo(baseJar).isFile())
            return fail(i18n::text("compat.jars.client.base_jar_not_found").arg(baseJar));
        basePath = baseJar;
        if (!sha256File(basePath, &baseDigest, error)) return false;
    }

    // 合成键只由基底内容与启用的补丁哈希顺序决定：任一来源变化都会换键，旧缓存不复用。
    // 启用补丁的缓存路径与内容哈希先逐个核对：合成缓存命中也不能掩盖补丁 blob
    // 缺失、损坏、是符号链接或越界，否则会继续使用与当前可信组件不符的旧核心。
    QCryptographicHash keyHash(QCryptographicHash::Sha256);
    keyHash.addData(kLayoutVersion);
    keyHash.addData("\nbase=");
    keyHash.addData(baseDigest.toHex());
    QVector<QString> patchPaths;
    patchPaths.reserve(activePatches.size());
    for (const Patch &patch : activePatches) {
        if (!isLowerHex64(patch.hash))
            return fail(i18n::text("compat.jars.client.patch_invalid_hash").arg(patch.name, patch.hash));
        QString blobPath;
        if (!verifiedArtifact(instanceDir, patch.hash, i18n::text("compat.jars.client.role_patch").arg(patch.name),
                              &blobPath, nullptr, error))
            return false;
        patchPaths.append(blobPath);
        keyHash.addData("\npatch=");
        keyHash.addData(patch.hash.toLatin1());
    }
    const QString key = digestHex(keyHash.result());

    // 客户端缓存目录同样必须在实例内且不含符号链接；缓存命中前先核对目录边界。
    QString clientsDir;
    QString clientsCanonical;
    {
        QString boundaryError;
        if (!managedDirectory(instanceDir, kClientsRel, false, &clientsDir, &clientsCanonical, &boundaryError)) {
            setError(error, i18n::text("compat.jars.client.cache_unavailable").arg(boundaryError));
            return false;
        }
    }
    const QString outputPath = clientsDir + QLatin1Char('/') + key + QStringLiteral(".jar");
    const QString stampPath = clientsDir + QLatin1Char('/') + key + QStringLiteral(".sha256");

    // 缓存命中：输出文件与指纹都必须是受管目录内、规范路径相符的普通文件（不是
    // 符号链接），且指纹记录的 SHA256 与输出内容一致才复用；缺失、被破坏或被换成
    // 链接时重建。
    QString outputCanonical;
    QString stampCanonical;
    if (managedRegularFile(clientsDir, clientsCanonical, key + QStringLiteral(".jar"), &outputCanonical)
        && managedRegularFile(clientsDir, clientsCanonical, key + QStringLiteral(".sha256"), &stampCanonical)) {
        QFile stamp(stampCanonical);
        if (stamp.open(QIODevice::ReadOnly)) {
            const QString recorded = QString::fromLatin1(stamp.readAll()).trimmed();
            QByteArray actual;
            if (isLowerHex64(recorded) && sha256File(outputCanonical, &actual, nullptr)
                && digestHex(actual) == recorded) {
                if (clientJar) *clientJar = outputPath;
                return true;
            }
        }
    }

    // 读取并索引全部来源：基底 + 依次启用的补丁。
    struct Source {
        QString path;
        QString role;
        ScanResult scan;
    };
    QVector<Source> sources;
    sources.reserve(1 + activePatches.size());
    {
        Source base;
        base.path = basePath;
        base.role = useReplacement ? i18n::text("compat.jars.client.role_replacement") : i18n::text("compat.jars.client.role_base");
        if (isCancelled()) return fail(i18n::text("compat.jars.cancelled"));
        if (!scanArchive(basePath, limits, ScanPurpose::Index, &base.scan, error, cancelled)) return false;
        sources.append(base);
    }
    for (int i = 0; i < activePatches.size(); ++i) {
        if (isCancelled()) return fail(i18n::text("compat.jars.cancelled"));
        const Patch &patch = activePatches.at(i);
        Source source;
        source.path = patchPaths.at(i);
        source.role = i18n::text("compat.jars.client.role_patch").arg(patch.name);
        if (!scanArchive(source.path, limits, ScanPurpose::Index, &source.scan, error, cancelled))
            return false;
        sources.append(source);
    }

    // 合并清单主属性，计算最终条目归属（后来源覆盖前来源）并整理输出。
    QList<ManifestAttr> manifestAttrs;
    QHash<QString, int> manifestPositions;
    QHash<QString, FinalRef> finalRefs;
    QSet<QString> dropped;
    for (int i = 0; i < sources.size(); ++i) {
        const ScanResult &scan = sources.at(i).scan;
        if (scan.hasManifest) {
            QList<ManifestAttr> parsed;
            QString why;
            if (!parseManifestMain(scan.manifest, &parsed, &why))
                return fail(i18n::text("compat.jars.client.manifest_invalid").arg(sources.at(i).role, why));
            mergeManifest(&manifestAttrs, &manifestPositions, parsed);
        }
        for (const ScannedEntry &entry : scan.entries) {
            if (isDroppedOnMerge(entry.name)) {
                dropped.insert(entry.name);
                continue;
            }
            finalRefs.insert(entry.name, FinalRef{i, entry.size});
        }
    }
    // 后来源覆盖前来源时，早先来源中的同名条目不再需要写出。
    QVector<QSet<QString>> needed(sources.size());
    qint64 outputBytes = 0;
    for (auto it = finalRefs.constBegin(); it != finalRefs.constEnd(); ++it) {
        needed[it.value().source].insert(it.key());
        outputBytes += it.value().size;
    }
    const QByteArray manifestBytes = formatManifest(finalizeManifest(manifestAttrs));
    if (qint64(finalRefs.size()) + 1 > limits.maxEntries)
        return fail(i18n::text("compat.jars.client.too_many_entries").arg(limits.maxEntries));
    if (outputBytes + manifestBytes.size() > limits.maxTotalBytes)
        return fail(i18n::text("compat.jars.client.too_large").arg(limits.maxTotalBytes));

    // 创建/核对客户端缓存目录：仍必须在实例内且不含符号链接。
    {
        QString boundaryError;
        if (!managedDirectory(instanceDir, kClientsRel, true, &clientsDir, &clientsCanonical, &boundaryError)) {
            setError(error, i18n::text("compat.jars.client.cache_unavailable").arg(boundaryError));
            return false;
        }
    }
    // 输出与指纹若被换成符号链接，只删除链接入口后写回普通文件，绝不写入链接目标；
    // 若被目录等非普通文件占用则拒绝覆盖，不删除无关文件。
    for (const QString &target : {outputPath, stampPath}) {
        const QFileInfo info(target);
        if (info.isSymLink()) {
            if (!QFile::remove(target))
                return fail(i18n::text("compat.jars.client.remove_symlink_failed").arg(target));
        } else if (info.exists() && !info.isFile()) {
            return fail(i18n::text("compat.jars.client.cache_path_occupied").arg(target));
        }
    }
    QSaveFile outputFile(outputPath);
    if (!outputFile.open(QIODevice::WriteOnly))
        return fail(i18n::text("compat.jars.client.write_cache_failed").arg(outputPath, outputFile.errorString()));

    Utf8LocaleGuard locale;
    archive *writer = archive_write_new();
    if (!writer) {
        outputFile.cancelWriting();
        return fail(i18n::text("compat.jars.client.writer_init_failed"));
    }
    auto failWrite = [&](const QString &message) {
        if (writer) {
            archive_write_free(writer);
            writer = nullptr;
        }
        outputFile.cancelWriting();
        return fail(message);
    };
    if (archive_write_set_format_zip(writer) != ARCHIVE_OK)
        return failWrite(i18n::text("compat.jars.client.writer_format_failed").arg(archiveError(writer)));
    // 优先使用 deflate 压缩；个别 libarchive 构建未带 zlib 时退回库默认方式。
    archive_write_set_format_option(writer, "zip", "compression", "deflate");
    // 自定义写出回调默认把最后一块补齐到 10240 字节；JAR 末尾多出的零会让中央目录结束
    // 记录不在文件末尾，Java 的 JarFile 将拒绝读取，因此关闭补齐。
    if (archive_write_set_bytes_in_last_block(writer, 1) != ARCHIVE_OK)
        return failWrite(i18n::text("compat.jars.client.writer_block_failed").arg(archiveError(writer)));
    if (archive_write_open2(writer, &outputFile, saveOpen, saveWrite, saveClose, nullptr) != ARCHIVE_OK)
        return failWrite(i18n::text("compat.jars.client.write_cache_failed").arg(outputPath, archiveError(writer)));

    // MANIFEST.MF 放在第一个条目，兼容按流读取清单的工具。
    {
        QString why;
        if (!writeEntryHeader(writer, QString::fromLatin1(kManifestName), manifestBytes.size(), &why))
            return failWrite(why);
        if (manifestBytes.size() > 0
            && archive_write_data(writer, manifestBytes.constData(), size_t(manifestBytes.size()))
                   != manifestBytes.size())
            return failWrite(i18n::text("compat.jars.client.write_manifest_failed").arg(archiveError(writer)));
    }

    QByteArray buffer(kChunkSize, Qt::Uninitialized);
    for (int i = 0; i < sources.size(); ++i) {
        if (needed.at(i).isEmpty()) continue;
        if (isCancelled()) return failWrite(i18n::text("compat.jars.cancelled"));
        ReaderPtr reader(archive_read_new());
        if (!reader) return failWrite(i18n::text("compat.jars.jar.reader_init_failed"));
        archive_read_support_filter_all(reader.get());
        archive_read_support_format_zip(reader.get());
        if (!openArchiveReader(reader.get(), sources.at(i).path))
            return failWrite(i18n::text("compat.jars.client.unreadable")
                                 .arg(sources.at(i).role, archiveError(reader.get())));
        int writtenForSource = 0;
        archive_entry *entry = nullptr;
        while (true) {
            if (isCancelled()) return failWrite(i18n::text("compat.jars.cancelled"));
            const int rc = archive_read_next_header(reader.get(), &entry);
            if (rc == ARCHIVE_EOF) break;
            if (rc != ARCHIVE_OK)
                return failWrite(i18n::text("compat.jars.client.cache_corrupt_unreadable")
                                     .arg(sources.at(i).role, archiveError(reader.get())));
            const QString name = entryPath(entry);
            if (!needed.at(i).contains(name)) {
                if (archive_read_data_skip(reader.get()) != ARCHIVE_OK)
                    return failWrite(i18n::text("compat.jars.client.cache_corrupt")
                                         .arg(sources.at(i).role, archiveError(reader.get())));
                continue;
            }
            const FinalRef ref = finalRefs.value(name);
            if (ref.source != i)
                return failWrite(i18n::text("compat.jars.client.internal_entry_owner").arg(name));
            QString why;
            if (!writeEntryHeader(writer, name, ref.size, &why)) return failWrite(why);
            qint64 fed = 0;
            while (true) {
                if (isCancelled()) return failWrite(i18n::text("compat.jars.cancelled"));
                const la_ssize_t n = archive_read_data(reader.get(), buffer.data(), buffer.size());
                if (n == 0) break;
                if (n < 0)
                    return failWrite(i18n::text("compat.jars.client.entry_unreadable")
                                         .arg(sources.at(i).role, name, archiveError(reader.get())));
                if (fed + n > ref.size)
                    return failWrite(i18n::text("compat.jars.client.entry_exceeds_declared")
                                         .arg(sources.at(i).role, name));
                const la_ssize_t put = archive_write_data(writer, buffer.constData(), size_t(n));
                if (put != n)
                    return failWrite(i18n::text("compat.jars.client.write_entry_failed").arg(name, archiveError(writer)));
                fed += n;
            }
            if (fed != ref.size)
                return failWrite(i18n::text("compat.jars.client.entry_size_mismatch")
                                     .arg(sources.at(i).role, name));
            ++writtenForSource;
        }
        if (writtenForSource != needed.at(i).size())
            return failWrite(i18n::text("compat.jars.client.entry_index_mismatch").arg(sources.at(i).role));
    }

    if (archive_write_close(writer) != ARCHIVE_OK) {
        const QString detail = archiveError(writer);
        return failWrite(i18n::text("compat.jars.client.finish_write_failed").arg(detail));
    }
    archive_write_free(writer);
    writer = nullptr;
    // 提交前再次核对缓存目录边界：目录在写入期间被换成符号链接或目标被非普通文件
    // 占用时取消，不把合成结果写到实例外，也不覆盖非普通文件。
    {
        QString stillDir;
        QString stillCanonical;
        QString boundaryError;
        if (!managedDirectory(instanceDir, kClientsRel, false, &stillDir, &stillCanonical, &boundaryError)) {
            outputFile.cancelWriting();
            return fail(boundaryError);
        }
        if (!samePath(stillDir, clientsDir) || !samePath(stillCanonical, clientsCanonical)) {
            outputFile.cancelWriting();
            return fail(i18n::text("compat.jars.client.cache_dir_changed").arg(clientsDir));
        }
    }
    if (!outputFile.commit()) {
        const QString detail = outputFile.errorString();
        outputFile.cancelWriting();
        return fail(i18n::text("compat.jars.client.save_cache_failed").arg(outputPath, detail));
    }

    // 提交后核对输出确实是受管目录内的普通文件，再按内容计算摘要；指纹写失败不影响本次结果。
    const QFileInfo savedOutput(outputPath);
    const QString savedCanonical = savedOutput.canonicalFilePath();
    if (savedOutput.isSymLink() || !savedOutput.isFile() || clientsCanonical.size() == 0
        || !samePath(savedCanonical, clientsCanonical + QLatin1Char('/') + key + QStringLiteral(".jar"))) {
        return fail(i18n::text("compat.jars.client.cache_verify_failed").arg(outputPath));
    }
    QByteArray outDigest;
    if (sha256File(savedCanonical, &outDigest, nullptr)) {
        const QFileInfo stampInfo(stampPath);
        bool stampSafe = true;
        if (stampInfo.isSymLink()) {
            // 指纹被换成符号链接：只移除链接入口再写回普通指纹文件，绝不写到链接目标。
            if (!QFile::remove(stampPath)) stampSafe = false;
        } else if (stampInfo.exists() && !stampInfo.isFile()) {
            stampSafe = false; // 被非普通文件占用时不覆盖、不删除
        }
        if (stampSafe) {
            QSaveFile stamp(stampPath);
            if (stamp.open(QIODevice::WriteOnly)) {
                stamp.write(outDigest.toHex() + '\n');
                stamp.commit();
            }
        }
    }
    if (clientJar) *clientJar = outputPath;
    return true;
}

} // namespace components
