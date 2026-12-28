#include "packarchive.h"

#include <archive.h>
#include <archive_entry.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <memory>

#if defined(Q_OS_LINUX)
#include <langinfo.h>
#include <locale.h>
#endif

namespace packs {
namespace {

constexpr qint64 kMaxPathBytes = 4096;
constexpr int kMaxSegmentBytes = 255;
constexpr int kMaxWalkDepth = 128;
constexpr int kMaxExportEntries = 100000;
constexpr int kChunkSize = 256 * 1024;

void setError(QString *error, const QString &text)
{
    if (error) *error = text;
}

// libarchive 用当前线程的 locale 把 UTF-16（7z）或 UTF-8（zip）的路径转成本地多字节。
// 桌面通常是 UTF-8，但在 LC_ALL=C 的测试或服务环境里中文名会直接读取失败；
// 这里只为本线程临时切到 UTF-8 的 LC_CTYPE，不改变其他线程和进程的 locale。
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

QString archiveError(archive *reader)
{
    const char *text = reader ? archive_error_string(reader) : nullptr;
    return text && *text ? QString::fromUtf8(text) : QStringLiteral("未知错误");
}

QString entryPath(archive_entry *entry)
{
    if (const char *utf8 = archive_entry_pathname_utf8(entry)) return QString::fromUtf8(utf8);
    if (const char *plain = archive_entry_pathname(entry)) return QString::fromLocal8Bit(plain);
    if (const wchar_t *wide = archive_entry_pathname_w(entry)) return QString::fromWCharArray(wide);
    return {};
}

QString duplicateKey(const QString &path)
{
    return path.normalized(QString::NormalizationForm_C).toCaseFolded();
}

bool samePath(const QString &a, const QString &b)
{
    if (a.isEmpty() || b.isEmpty()) return false;
#ifdef Q_OS_WIN
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif
}

// 绝对路径 path 是否严格位于 root 之内（两者都应是已清理/规范化的绝对路径）。
bool isUnder(const QString &path, const QString &root)
{
    if (path.isEmpty() || root.isEmpty()) return false;
    if (root == QStringLiteral("/")) return path.startsWith(QLatin1Char('/')) && path != root;
    return path.startsWith(root + QLatin1Char('/'));
}

QFileDevice::Permissions permissionsFromMode(int mode)
{
    QFileDevice::Permissions result;
    if (mode & 0400) result |= QFileDevice::ReadOwner;
    if (mode & 0200) result |= QFileDevice::WriteOwner;
    if (mode & 0100) result |= QFileDevice::ExeOwner;
    if (mode & 0040) result |= QFileDevice::ReadGroup;
    if (mode & 0020) result |= QFileDevice::WriteGroup;
    if (mode & 0010) result |= QFileDevice::ExeGroup;
    if (mode & 0004) result |= QFileDevice::ReadOther;
    if (mode & 0002) result |= QFileDevice::WriteOther;
    if (mode & 0001) result |= QFileDevice::ExeOther;
    return result;
}

int unixModeFromInfo(const QFileInfo &info, bool directory)
{
    const auto p = info.permissions();
    int mode = 0;
    if (p & QFileDevice::ReadOwner) mode |= 0400;
    if (p & QFileDevice::WriteOwner) mode |= 0200;
    if (p & QFileDevice::ExeOwner) mode |= 0100;
    if (p & QFileDevice::ReadGroup) mode |= 0040;
    if (p & QFileDevice::WriteGroup) mode |= 0020;
    if (p & QFileDevice::ExeGroup) mode |= 0010;
    if (p & QFileDevice::ReadOther) mode |= 0004;
    if (p & QFileDevice::WriteOther) mode |= 0002;
    if (p & QFileDevice::ExeOther) mode |= 0001;
    if (mode == 0) mode = directory ? 0755 : 0644;
    return mode;
}

struct SensitiveSets {
    QSet<QString> files;
    QSet<QString> dirs;
};

const SensitiveSets &sensitiveSets()
{
    static const SensitiveSets sets = [] {
        SensitiveSets s;
        s.files = {
            QStringLiteral("accounts.json"),
            QStringLiteral("launcher_accounts.json"),
            QStringLiteral("credentials.json"),
            QStringLiteral("tokens.json"),
            QStringLiteral("auth.json"),
            QStringLiteral("msa.json"),
            QStringLiteral("diagnostics.log"),
            QStringLiteral("launcher.log"),
            QStringLiteral("authlib-injector.log"),
            QStringLiteral("launcher_profiles.json"),
            QStringLiteral("usercache.json"),
            QStringLiteral("usernamecache.json"),
        };
        s.dirs = {
            QStringLiteral(".launcher"),
            QStringLiteral("logs"),
            QStringLiteral("crash-reports"),
            QStringLiteral("credentials"),
            QStringLiteral("tokens"),
            QStringLiteral(".credentials"),
        };
        return s;
    }();
    return sets;
}

bool isSensitiveFile(const QString &nameLower)
{
    return sensitiveSets().files.contains(nameLower)
        || nameLower.endsWith(QStringLiteral(".log"))
        || nameLower.endsWith(QStringLiteral(".part"))
        || nameLower.endsWith(QStringLiteral(".part.meta"));
}

bool isSensitiveDir(const QString &nameLower)
{
    return sensitiveSets().dirs.contains(nameLower);
}

bool isSensitiveTopLevel(const QString &nameLower)
{
    return isSensitiveFile(nameLower) || isSensitiveDir(nameLower);
}

bool hasLineBreakOrNul(const QString &value)
{
    for (const QChar ch : value) {
        const ushort u = ch.unicode();
        if (u == 0 || u == 0x0a || u == 0x0d) return true;
    }
    return false;
}

bool hasNul(const QString &value)
{
    return value.contains(QChar(0));
}

QString escapeDescription(const QString &text)
{
    const QChar backslash(0x5c);
    QString out;
    out.reserve(text.size() + 8);
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == backslash) {
            out += backslash;
            out += backslash;
        } else if (ch == QLatin1Char('\n')) {
            out += backslash;
            out += QLatin1Char('n');
        } else if (ch == QLatin1Char('\r')) {
            if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('\n')) ++i;
            out += backslash;
            out += QLatin1Char('n');
        } else {
            out += ch;
        }
    }
    return out;
}

QString archiveKey(const QString &path)
{
    return path.normalized(QString::NormalizationForm_C).toCaseFolded();
}

// =============================== unpack ===============================

struct ReadCloser {
    void operator()(archive *value) const
    {
        if (value) archive_read_free(value);
    }
};

// 返回相对路径的父目录是否都已就绪；越界、符号链接或同名文件占用时失败。
bool ensureParents(const QString &rootAbs, const QString &relative, QList<QString> *createdDirs,
                   QString *bad)
{
    const int slash = relative.lastIndexOf(QLatin1Char('/'));
    if (slash < 0) return true;
    QString prefix;
    const QStringList parts = relative.left(slash).split(QLatin1Char('/'));
    for (const QString &part : parts) {
        prefix = prefix.isEmpty() ? part : prefix + QLatin1Char('/') + part;
        const QString directory = rootAbs + QLatin1Char('/') + prefix;
        const QFileInfo info(directory);
        if (info.isSymLink()) {
            if (bad) *bad = prefix;
            return false;
        }
        if (info.exists()) {
            if (!info.isDir()) {
                if (bad) *bad = prefix;
                return false;
            }
            continue;
        }
        if (!QDir().mkdir(directory)) {
            if (bad) *bad = prefix;
            return false;
        }
        createdDirs->append(directory);
    }
    return true;
}

void removeCreated(const QList<QString> &files, const QList<QString> &directories)
{
    for (int i = files.size() - 1; i >= 0; --i) QFile::remove(files.at(i));
    for (int i = directories.size() - 1; i >= 0; --i) QDir().rmdir(directories.at(i));
}

struct DirProperties {
    QString path;
    int mode = 0;
};

bool unpackInternal(const QString &archivePath, const QString &root, const Context &ctx,
                    QString *error, const UnpackLimits &limits)
{
    setError(error, QString());
    if (archivePath.isEmpty()) { setError(error, QStringLiteral("缺少要解压的整合包文件。")); return false; }
    if (root.isEmpty()) { setError(error, QStringLiteral("缺少解压目标目录。")); return false; }
    if (ctx.cancelled()) { setError(error, QStringLiteral("已取消")); return false; }
    const QFileInfo archiveInfo(archivePath);
    if (!archiveInfo.isFile()) { setError(error, QStringLiteral("找不到整合包文件：%1").arg(archivePath)); return false; }
    const QFileInfo rootInfo(root);
    if (rootInfo.exists() && !rootInfo.isDir()) {
        setError(error, QStringLiteral("解压目标不是目录：%1").arg(root));
        return false;
    }
    if (!rootInfo.exists() && !QDir().mkpath(root)) {
        setError(error, QStringLiteral("无法创建解压目录：%1").arg(root));
        return false;
    }
    const QString rootAbs = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
    if (rootAbs.isEmpty() || QDir(rootAbs).isRoot()) {
        setError(error, QStringLiteral("不能直接解压到磁盘根目录。"));
        return false;
    }
    const QFileInfo cleanRoot(rootAbs);
    if (cleanRoot.isSymLink() && cleanRoot.isDir()) {
        // 目标目录本身可以是符号链接（例如 /tmp 指向 /private/tmp），只拒绝其内部的链接。
    }
    if (!QDir(rootAbs).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                                 | QDir::NoDotAndDotDot).isEmpty()) {
        setError(error, QStringLiteral("解压目录必须为空：%1").arg(root));
        return false;
    }

    Utf8LocaleGuard locale;
    std::unique_ptr<archive, ReadCloser> reader(archive_read_new());
    if (!reader) { setError(error, QStringLiteral("无法初始化压缩包读取器。")); return false; }
    archive_read_support_filter_all(reader.get());
    archive_read_support_format_zip(reader.get());
    archive_read_support_format_7zip(reader.get());
#if defined(Q_OS_WIN)
    int opened = archive_read_open_filename_w(reader.get(), archivePath.toStdWString().c_str(), kChunkSize);
#else
    const QByteArray encoded = QFile::encodeName(archivePath);
    int opened = archive_read_open_filename(reader.get(), encoded.constData(), kChunkSize);
#endif
    if (opened != ARCHIVE_OK) {
        const QString detail = archiveError(reader.get());
        setError(error, QStringLiteral("不是受支持的整合包压缩文件（仅支持 zip、mrpack 与 7z）：%1").arg(detail));
        return false;
    }

    QList<QString> createdFiles;
    QList<QString> createdDirs;
    QList<DirProperties> dirProperties;
    QSet<QString> seen;
    int entryCount = 0;
    qint64 totalWritten = 0;
    qint64 totalDeclared = 0;
    bool formatChecked = false;
    bool formatSupported = false;
    auto cleanup = [&]() { removeCreated(createdFiles, createdDirs); };
    auto report = [&](const QString &name, qint64 done) {
        if (ctx.progress) ctx.progress(QStringLiteral("解压 %1").arg(name), done, 0);
    };

    QByteArray buffer(kChunkSize, Qt::Uninitialized);
    archive_entry *entry = nullptr;
    int rc = ARCHIVE_OK;
    while (true) {
        if (ctx.cancelled()) { cleanup(); setError(error, QStringLiteral("已取消")); return false; }
        rc = archive_read_next_header(reader.get(), &entry);
        if (rc == ARCHIVE_EOF) break;
        if (rc != ARCHIVE_OK) {
            const QString detail = archiveError(reader.get());
            cleanup();
            setError(error, QStringLiteral("压缩包损坏或无法读取：%1").arg(detail));
            return false;
        }
        const int format = archive_format(reader.get());
        if (!formatChecked) {
            formatChecked = true;
            const int base = format & ARCHIVE_FORMAT_BASE_MASK;
            formatSupported = base == ARCHIVE_FORMAT_ZIP || base == ARCHIVE_FORMAT_7ZIP;
            if (!formatSupported) {
                cleanup();
                setError(error, QStringLiteral("不是受支持的整合包压缩文件（仅支持 zip、mrpack 与 7z）。"));
                return false;
            }
        }

        ++entryCount;
        if (entryCount > limits.maxEntries) {
            cleanup();
            setError(error, QStringLiteral("压缩包条目过多（超过 %1 项）。").arg(limits.maxEntries));
            return false;
        }

        QString name = entryPath(entry);
        const QString displayName = name.isEmpty() ? QStringLiteral("(未知)") : name;
        const auto filetype = archive_entry_filetype(entry);
        if (archive_entry_symlink(entry) != nullptr || archive_entry_hardlink(entry) != nullptr
            || filetype == AE_IFLNK) {
            cleanup();
            setError(error, QStringLiteral("压缩包包含链接条目，已拒绝：%1").arg(displayName));
            return false;
        }
        const bool directory = filetype == AE_IFDIR || (filetype == 0 && name.endsWith(QLatin1Char('/')));
        if (!directory && filetype != 0 && filetype != AE_IFREG) {
            cleanup();
            setError(error, QStringLiteral("压缩包包含不支持的文件类型：%1").arg(displayName));
            return false;
        }
        if (directory && name.endsWith(QLatin1Char('/'))) name.chop(1);
        if (!safePath(name)) {
            cleanup();
            setError(error, QStringLiteral("压缩包包含不安全的路径，已拒绝：%1").arg(displayName));
            return false;
        }
        const QString key = archiveKey(name);
        if (seen.contains(key)) {
            cleanup();
            setError(error, QStringLiteral("压缩包包含重复的路径：%1").arg(name));
            return false;
        }
        seen.insert(key);
        const QString target = rootAbs + QLatin1Char('/') + name;

        if (directory) {
            const QFileInfo info(target);
            if (info.isSymLink()) {
                cleanup();
                setError(error, QStringLiteral("解压目标包含符号链接：%1").arg(name));
                return false;
            }
            if (info.exists()) {
                if (!info.isDir()) {
                    cleanup();
                    setError(error, QStringLiteral("压缩包路径冲突：%1").arg(name));
                    return false;
                }
            } else {
                QString bad;
                if (!ensureParents(rootAbs, name, &createdDirs, &bad)) {
                    cleanup();
                    setError(error, QStringLiteral("压缩包路径冲突或包含链接：%1").arg(bad));
                    return false;
                }
                if (!QDir().mkdir(target)) {
                    cleanup();
                    setError(error, QStringLiteral("无法创建目录：%1").arg(name));
                    return false;
                }
                createdDirs.append(target);
            }
            const int mode = int(archive_entry_perm(entry)) & 0777;
            if (mode != 0) dirProperties.append(DirProperties{target, mode});
            continue;
        }

        // 普通文件：先检查声明大小，再写盘，边读边按实际字节复核上限。
        if (archive_entry_size_is_set(entry)) {
            const qint64 declared = archive_entry_size(entry);
            if (declared < 0) {
                cleanup();
                setError(error, QStringLiteral("压缩包条目大小异常：%1").arg(name));
                return false;
            }
            if (declared > limits.maxEntryBytes) {
                cleanup();
                setError(error, QStringLiteral("压缩包单个文件过大：%1").arg(name));
                return false;
            }
            if (declared > limits.maxTotalBytes - totalDeclared) {
                cleanup();
                setError(error, QStringLiteral("压缩包解压后总大小超出上限。"));
                return false;
            }
            totalDeclared += declared;
        }
        QString bad;
        if (!ensureParents(rootAbs, name, &createdDirs, &bad)) {
            cleanup();
            setError(error, QStringLiteral("压缩包路径冲突或包含链接：%1").arg(bad));
            return false;
        }
        const QFileInfo targetInfo(target);
        if (targetInfo.isSymLink() || targetInfo.exists()) {
            cleanup();
            setError(error, QStringLiteral("压缩包路径重复或冲突：%1").arg(name));
            return false;
        }
        QFile output(target);
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            cleanup();
            setError(error, QStringLiteral("无法写入 %1：%2").arg(name, output.errorString()));
            return false;
        }
        createdFiles.append(target);
        qint64 entryWritten = 0;
        bool ok = true;
        QString failure;
        while (true) {
            if (ctx.cancelled()) { ok = false; failure = QStringLiteral("已取消"); break; }
            const la_ssize_t got = archive_read_data(reader.get(), buffer.data(), size_t(buffer.size()));
            if (got == 0) break;
            if (got < 0) {
                ok = false;
                failure = QStringLiteral("压缩包数据损坏：%1").arg(archiveError(reader.get()));
                break;
            }
            entryWritten += got;
            totalWritten += got;
            if (entryWritten > limits.maxEntryBytes) {
                ok = false;
                failure = QStringLiteral("压缩包单个文件过大：%1").arg(name);
                break;
            }
            if (totalWritten > limits.maxTotalBytes) {
                ok = false;
                failure = QStringLiteral("压缩包解压后总大小超出上限。");
                break;
            }
            const qint64 put = output.write(buffer.constData(), got);
            if (put != got) {
                ok = false;
                failure = QStringLiteral("写入 %1 失败：%2").arg(name, output.errorString());
                break;
            }
            report(name, totalWritten);
        }
        if (!ok) {
            output.close();
            cleanup();
            setError(error, failure);
            return false;
        }
        if (!output.flush()) {
            const QString detail = output.errorString();
            output.close();
            cleanup();
            setError(error, QStringLiteral("写入 %1 失败：%2").arg(name, detail));
            return false;
        }
        if (archive_entry_mtime_is_set(entry)) {
            const time_t seconds = archive_entry_mtime(entry);
            if (seconds > 0) {
                const QDateTime modified = QDateTime::fromSecsSinceEpoch(qint64(seconds));
                output.setFileTime(modified, QFileDevice::FileModificationTime);
            }
        }
        output.close();
        const int mode = int(archive_entry_perm(entry)) & 0777;
        if (mode != 0) QFile::setPermissions(target, permissionsFromMode(mode));
        else QFile::setPermissions(target, permissionsFromMode(0644));
    }

    // 空 zip 在读完前不报告格式；此时再确认一次只接受 zip / 7z。
    if (!formatChecked) {
        const int base = archive_format(reader.get()) & ARCHIVE_FORMAT_BASE_MASK;
        if (base != ARCHIVE_FORMAT_ZIP && base != ARCHIVE_FORMAT_7ZIP) {
            cleanup();
            setError(error, QStringLiteral("不是受支持的整合包压缩文件（仅支持 zip、mrpack 与 7z）。"));
            return false;
        }
    }

    // 目录权限最后从深到浅设置：先设只读权限会挡住后续子文件写入。
    for (int i = dirProperties.size() - 1; i >= 0; --i) {
        const auto &item = dirProperties.at(i);
        QFile::setPermissions(item.path, permissionsFromMode(item.mode));
    }
    if (ctx.progress) ctx.progress(QStringLiteral("解压完成"), totalWritten, totalWritten);
    return true;
}

// ============================== copyFile ==============================

bool componentsHaveSymlink(const QString &rootAbs, const QString &relative, bool includeLast,
                           QString *bad)
{
    const QStringList parts = relative.split(QLatin1Char('/'));
    QString prefix;
    const int count = includeLast ? parts.size() : int(parts.size()) - 1;
    for (int i = 0; i < count; ++i) {
        prefix = prefix.isEmpty() ? parts.at(i) : prefix + QLatin1Char('/') + parts.at(i);
        const QFileInfo info(rootAbs + QLatin1Char('/') + prefix);
        if (info.isSymLink()) {
            if (bad) *bad = prefix;
            return true;
        }
    }
    return false;
}

// =============================== writeLqj ==============================

enum class ExportKind { Meta, Directory, File };

struct ExportEntry {
    ExportKind kind = ExportKind::File;
    QString archivePath;
    QString sourcePath;
    QByteArray content;
    qint64 size = 0;
    int mode = 0644;
    qint64 mtimeSecs = 0;
    int mtimeNsec = 0;
};

struct ExportCollector {
    QString root;
    QString rootCanonical;
    QString outputAbs;
    QString outputCanonical;
    QSet<QString> remotePaths;
    QList<ExportEntry> entries;
    QSet<QString> dataKeys;
    QString error;

    static QString keyOf(const QString &path)
    {
        return path.normalized(QString::NormalizationForm_C).toCaseFolded();
    }

    bool isOutput(const QString &full, const QString &canonical) const
    {
        if (!outputCanonical.isEmpty() && !canonical.isEmpty()
            && samePath(outputCanonical, canonical))
            return true;
        return !outputAbs.isEmpty() && samePath(QDir::cleanPath(full), outputAbs);
    }

    bool addFile(const QString &relative, const QString &full, const QFileInfo &info)
    {
        const QString key = keyOf(relative);
        if (remotePaths.contains(key)) return true; // 远程模组只记入 mods.txt
        if (dataKeys.contains(key)) {
            error = QStringLiteral("导出路径重复：%1").arg(relative);
            return false;
        }
        if (info.isSymLink()) {
            error = QStringLiteral("导出内容包含符号链接：%1").arg(relative);
            return false;
        }
        const QString canonical = info.canonicalFilePath();
        if (canonical.isEmpty() || !isUnder(canonical, rootCanonical)) {
            error = QStringLiteral("导出路径越界或不可读：%1").arg(relative);
            return false;
        }
        if (isOutput(full, canonical)) return true; // 不把输出文件自身打进包里
        dataKeys.insert(key);
        ExportEntry entry;
        entry.kind = ExportKind::File;
        entry.archivePath = QStringLiteral("data/") + relative;
        entry.sourcePath = full;
        entry.size = info.size();
        entry.mode = unixModeFromInfo(info, false);
        const QDateTime modified = info.lastModified();
        if (modified.isValid()) {
            entry.mtimeSecs = modified.toSecsSinceEpoch();
            entry.mtimeNsec = modified.time().msec() * 1000000;
        }
        entries.append(entry);
        return true;
    }

    bool addDirectory(const QString &relative, const QString &full, const QFileInfo &info)
    {
        const QString key = keyOf(relative);
        if (dataKeys.contains(key)) {
            error = QStringLiteral("导出路径重复：%1").arg(relative);
            return false;
        }
        dataKeys.insert(key);
        ExportEntry entry;
        entry.kind = ExportKind::Directory;
        entry.archivePath = QStringLiteral("data/") + relative;
        entry.sourcePath = full;
        entry.mode = unixModeFromInfo(info, true);
        const QDateTime modified = info.lastModified();
        if (modified.isValid()) {
            entry.mtimeSecs = modified.toSecsSinceEpoch();
            entry.mtimeNsec = modified.time().msec() * 1000000;
        }
        entries.append(entry);
        return true;
    }

    bool walk(const QString &relative, int depth)
    {
        if (depth > kMaxWalkDepth) {
            error = QStringLiteral("目录层级过深：%1").arg(relative);
            return false;
        }
        const QString full = root + QLatin1Char('/') + relative;
        const QFileInfo info(full);
        if (!info.isDir() || info.isSymLink()) {
            error = QStringLiteral("无法读取目录：%1").arg(relative);
            return false;
        }
        if (!info.isReadable()) {
            error = QStringLiteral("无法读取目录：%1").arg(relative);
            return false;
        }
        if (!addDirectory(relative, full, info)) return false;
        const QDir dir(full);
        const QFileInfoList children = dir.entryInfoList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &child : children) {
            const QString name = child.fileName();
            const QString lower = name.toLower();
            const QString childRelative = relative + QLatin1Char('/') + name;
            if (child.isSymLink()) {
                error = QStringLiteral("导出内容包含符号链接：%1").arg(childRelative);
                return false;
            }
            if (child.isDir()) {
                if (isSensitiveDir(lower)) continue;
                if (!walk(childRelative, depth + 1)) return false;
            } else if (child.isFile()) {
                if (isSensitiveFile(lower)) continue;
                if (!addFile(childRelative, child.filePath(), child)) return false;
            } else {
                error = QStringLiteral("导出内容包含不支持的文件类型：%1").arg(childRelative);
                return false;
            }
            if (entries.size() > kMaxExportEntries) {
                error = QStringLiteral("导出内容过多，请减少勾选的目录。");
                return false;
            }
        }
        return true;
    }

    bool take(const QString &relative)
    {
        const QString full = root + QLatin1Char('/') + relative;
        const QFileInfo info(full);
        if (!info.exists()) {
            error = QStringLiteral("找不到要导出的内容：%1").arg(relative);
            return false;
        }
        if (info.isDir()) return walk(relative, 0);
        if (info.isFile()) {
            const QString lower = info.fileName().toLower();
            if (isSensitiveFile(lower)) return true;
            return addFile(relative, full, info);
        }
        error = QStringLiteral("不支持的文件类型：%1").arg(relative);
        return false;
    }
};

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

} // namespace

bool safePath(const QString &relative)
{
    if (relative.isEmpty() || relative.size() > kMaxPathBytes) return false;
    if (relative.toUtf8().size() > kMaxPathBytes) return false;
    if (relative.startsWith(QLatin1Char('/')) || relative.endsWith(QLatin1Char('/'))) return false;
    for (const QChar ch : relative) {
        const ushort u = ch.unicode();
        if (u == 0 || u < 0x20 || u == 0x7f) return false;
        if (ch == QLatin1Char('\\') || ch == QLatin1Char(':')) return false;
        if (ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('"')
            || ch == QLatin1Char('|') || ch == QLatin1Char('?') || ch == QLatin1Char('*'))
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
    const QStringList parts = relative.split(QLatin1Char('/'));
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral(".."))
            return false;
        if (part.endsWith(QLatin1Char('.')) || part.endsWith(QLatin1Char(' '))) return false;
        if (part.toUtf8().size() > kMaxSegmentBytes) return false;
        const QString stem = part.section(QLatin1Char('.'), 0, 0).trimmed().toUpper();
        if (reserved.contains(stem)) return false;
    }
    return QDir::cleanPath(relative) == relative;
}

bool unpack(const QString &archive, const QString &root, const Context &ctx, QString *error)
{
    return unpackInternal(archive, root, ctx, error, UnpackLimits{});
}

bool unpackArchive(const QString &archive, const QString &root, const Context &ctx,
                   QString *error, const UnpackLimits &limits)
{
    return unpackInternal(archive, root, ctx, error, limits);
}

bool copyFile(const QString &sourceRoot, const QString &source, const QString &targetRoot,
              const QString &target, const Context &ctx, QString *error)
{
    setError(error, QString());
    if (ctx.cancelled()) { setError(error, QStringLiteral("已取消")); return false; }
    if (!safePath(source)) {
        setError(error, QStringLiteral("源路径不安全：%1").arg(source));
        return false;
    }
    if (!safePath(target)) {
        setError(error, QStringLiteral("目标路径不安全：%1").arg(target));
        return false;
    }
    const QFileInfo sourceRootInfo(sourceRoot);
    if (sourceRoot.isEmpty() || !sourceRootInfo.isDir()) {
        setError(error, QStringLiteral("源目录不可用：%1").arg(sourceRoot));
        return false;
    }
    if (targetRoot.isEmpty()) {
        setError(error, QStringLiteral("目标目录不可用。"));
        return false;
    }
    const QFileInfo targetRootInfo(targetRoot);
    if (targetRootInfo.exists() && !targetRootInfo.isDir()) {
        setError(error, QStringLiteral("目标目录不可用：%1").arg(targetRoot));
        return false;
    }
    if (!targetRootInfo.exists() && !QDir().mkpath(targetRoot)) {
        setError(error, QStringLiteral("无法创建目标目录：%1").arg(targetRoot));
        return false;
    }
    const QString sourceRootAbs = QDir::cleanPath(sourceRootInfo.absoluteFilePath());
    const QString targetRootAbs = QDir::cleanPath(QFileInfo(targetRoot).absoluteFilePath());
    if (QDir(sourceRootAbs).isRoot() || QDir(targetRootAbs).isRoot()) {
        setError(error, QStringLiteral("不能直接在磁盘根目录复制文件。"));
        return false;
    }
    const QString sourceRootCanonical = QFileInfo(sourceRootAbs).canonicalFilePath();
    const QString targetRootCanonical = QFileInfo(targetRootAbs).canonicalFilePath();
    if (sourceRootCanonical.isEmpty() || targetRootCanonical.isEmpty()) {
        setError(error, QStringLiteral("源目录或目标目录不可用。"));
        return false;
    }

    QString bad;
    if (componentsHaveSymlink(sourceRootAbs, source, true, &bad)) {
        setError(error, QStringLiteral("不允许复制符号链接或经由符号链接读取：%1").arg(bad));
        return false;
    }
    const QString sourcePath = sourceRootAbs + QLatin1Char('/') + source;
    const QFileInfo sourceInfo(sourcePath);
    if (!sourceInfo.exists() || sourceInfo.isSymLink()) {
        setError(error, QStringLiteral("找不到源文件：%1").arg(source));
        return false;
    }
    if (!sourceInfo.isFile()) {
        setError(error, QStringLiteral("源路径不是普通文件：%1").arg(source));
        return false;
    }
    const QString sourceCanonical = sourceInfo.canonicalFilePath();
    if (sourceCanonical.isEmpty() || !isUnder(sourceCanonical, sourceRootCanonical)) {
        setError(error, QStringLiteral("源路径越界：%1").arg(source));
        return false;
    }

    if (componentsHaveSymlink(targetRootAbs, target, false, &bad)) {
        setError(error, QStringLiteral("目标路径不能经由符号链接：%1").arg(bad));
        return false;
    }
    const QString targetPath = targetRootAbs + QLatin1Char('/') + target;
    const QFileInfo targetInfo(targetPath);
    if (targetInfo.isSymLink()) {
        setError(error, QStringLiteral("拒绝覆盖符号链接：%1").arg(target));
        return false;
    }
    if (targetInfo.exists()) {
        setError(error, QStringLiteral("目标已存在，拒绝覆盖：%1").arg(target));
        return false;
    }

    QList<QString> createdDirs;
    {
        const int slash = target.lastIndexOf(QLatin1Char('/'));
        QString prefix;
        if (slash > 0) {
            const QStringList parts = target.left(slash).split(QLatin1Char('/'));
            for (const QString &part : parts) {
                prefix = prefix.isEmpty() ? part : prefix + QLatin1Char('/') + part;
                const QString directory = targetRootAbs + QLatin1Char('/') + prefix;
                const QFileInfo info(directory);
                if (info.isSymLink()) {
                    removeCreated({}, createdDirs);
                    setError(error, QStringLiteral("目标路径不能经由符号链接：%1").arg(prefix));
                    return false;
                }
                if (info.exists()) {
                    if (!info.isDir()) {
                        removeCreated({}, createdDirs);
                        setError(error, QStringLiteral("目标路径被同名文件占用：%1").arg(prefix));
                        return false;
                    }
                    continue;
                }
                if (!QDir().mkdir(directory)) {
                    removeCreated({}, createdDirs);
                    setError(error, QStringLiteral("无法创建目标目录：%1").arg(prefix));
                    return false;
                }
                createdDirs.append(directory);
            }
        }
    }
    const QString parentCanonical = QFileInfo(QFileInfo(targetPath).absolutePath()).canonicalFilePath();
    if (parentCanonical.isEmpty()
        || (parentCanonical != targetRootCanonical && !isUnder(parentCanonical, targetRootCanonical))) {
        removeCreated({}, createdDirs);
        setError(error, QStringLiteral("目标路径越界：%1").arg(target));
        return false;
    }

    QFile input(sourcePath);
    if (!input.open(QIODevice::ReadOnly)) {
        removeCreated({}, createdDirs);
        setError(error, QStringLiteral("无法读取源文件 %1：%2").arg(source, input.errorString()));
        return false;
    }
    QFile output(targetPath);
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        removeCreated({}, createdDirs);
        setError(error, QStringLiteral("无法写入 %1：%2").arg(target, output.errorString()));
        return false;
    }
    QList<QString> createdFiles{targetPath};
    const qint64 total = input.size();
    qint64 written = 0;
    bool ok = true;
    QString failure;
    auto report = [&](qint64 done) {
        if (ctx.progress) ctx.progress(QStringLiteral("复制 %1").arg(source), done, total);
    };
    report(0);
    while (ok) {
        if (ctx.cancelled()) { ok = false; failure = QStringLiteral("已取消"); break; }
        const QByteArray chunk = input.read(kChunkSize);
        if (chunk.isEmpty()) break;
        qint64 offset = 0;
        while (offset < chunk.size()) {
            const qint64 put = output.write(chunk.constData() + offset, chunk.size() - offset);
            if (put <= 0) {
                ok = false;
                failure = QStringLiteral("写入 %1 失败：%2").arg(target, output.errorString());
                break;
            }
            offset += put;
        }
        if (!ok) break;
        written += chunk.size();
        report(written);
    }
    if (ok && input.error() != QFileDevice::NoError) {
        ok = false;
        failure = QStringLiteral("读取源文件 %1 失败：%2").arg(source, input.errorString());
    }
    if (ok && written != total) {
        ok = false;
        failure = QStringLiteral("源文件在复制期间发生变化：%1").arg(source);
    }
    if (ok && !output.flush()) {
        ok = false;
        failure = QStringLiteral("写入 %1 失败：%2").arg(target, output.errorString());
    }
    if (ok) {
        const QDateTime modified = sourceInfo.lastModified();
        if (modified.isValid()) output.setFileTime(modified, QFileDevice::FileModificationTime);
    }
    output.close();
    input.close();
    if (!ok) {
        removeCreated(createdFiles, createdDirs);
        setError(error, failure);
        return false;
    }
    QFile::setPermissions(targetPath, permissionsFromMode(unixModeFromInfo(sourceInfo, false)));
    if (ctx.progress) ctx.progress(QStringLiteral("复制完成"), total, total);
    setError(error, QString());
    return true;
}

bool writeLqj(const QString &instanceRoot, const Manifest &manifest, const QStringList &paths,
              const QString &output, const Context &ctx, QString *error)
{
    setError(error, QString());
    if (ctx.cancelled()) { setError(error, QStringLiteral("已取消")); return false; }
    if (output.isEmpty()) { setError(error, QStringLiteral("请先选择保存位置。")); return false; }

    // ---- 元数据校验 ----
    const QString name = manifest.name.trimmed();
    const QString version = manifest.version.trimmed();
    const QString icon = manifest.icon.trimmed();
    const QString minecraft = manifest.minecraft.trimmed();
    QString loader = manifest.loader.trimmed().toLower();
    if (loader.isEmpty() || loader == QStringLiteral("vanilla")) loader = QStringLiteral("none");
    // 原版整合包按 LQJ 契约不写 loaderVersion；即使调用方传入了残留值也清空。
    const QString loaderVersion = loader == QStringLiteral("none") ? QString() : manifest.loaderVersion.trimmed();
    if (name.isEmpty()) { setError(error, QStringLiteral("请填写整合包名称。")); return false; }
    if (version.isEmpty()) { setError(error, QStringLiteral("请填写整合包版本。")); return false; }
    if (minecraft.isEmpty()) { setError(error, QStringLiteral("整合包没有指定游戏版本。")); return false; }
    if (hasLineBreakOrNul(name)) { setError(error, QStringLiteral("整合包名称不能包含换行。")); return false; }
    if (hasLineBreakOrNul(icon)) { setError(error, QStringLiteral("图标不能包含换行。")); return false; }
    if (hasLineBreakOrNul(version)) { setError(error, QStringLiteral("整合包版本不能包含换行。")); return false; }
    if (hasLineBreakOrNul(minecraft)) { setError(error, QStringLiteral("游戏版本不能包含换行。")); return false; }
    if (hasLineBreakOrNul(loader)) { setError(error, QStringLiteral("模组加载器不能包含换行。")); return false; }
    if (hasLineBreakOrNul(loaderVersion)) { setError(error, QStringLiteral("加载器版本不能包含换行。")); return false; }
    if (hasNul(manifest.description)) { setError(error, QStringLiteral("整合包描述包含无效字符。")); return false; }

    // ---- 远程模组：只接受带明确来源 ID 的记录；没有记录时 mods.txt 仍写出零字节 ----
    QSet<QString> remotePaths;
    QStringList modLines;
    for (const File &file : manifest.files) {
        const QString platform = file.platform.trimmed().toLower();
        const bool supported = platform == QStringLiteral("modrinth")
            || platform == QStringLiteral("curseforge") || platform == QStringLiteral("ftb");
        const QString label = file.path.isEmpty() ? file.title : file.path;
        if (!supported || file.projectId.trimmed().isEmpty() || file.versionId.trimmed().isEmpty()) {
            setError(error, QStringLiteral("导出清单只能包含带明确来源 ID 的远程模组：%1").arg(label));
            return false;
        }
        if (!file.path.startsWith(QStringLiteral("mods/")) || !safePath(file.path)) {
            setError(error, QStringLiteral("远程模组路径不安全或不在 mods/ 下：%1").arg(label));
            return false;
        }
        const QString key = archiveKey(file.path);
        if (remotePaths.contains(key)) {
            setError(error, QStringLiteral("远程模组路径重复：%1").arg(file.path));
            return false;
        }
        remotePaths.insert(key);
        File normalized = file;
        normalized.platform = platform;
        normalized.projectId = file.projectId.trimmed();
        normalized.versionId = file.versionId.trimmed();
        const QString line = modLine(normalized);
        if (line.isEmpty() || hasLineBreakOrNul(line)) {
            setError(error, QStringLiteral("无法生成远程模组记录：%1").arg(label));
            return false;
        }
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(line.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            setError(error, QStringLiteral("无法生成远程模组记录：%1").arg(label));
            return false;
        }
        modLines.append(line);
    }

    // ---- 实例根目录与输出位置 ----
    const QFileInfo rootInfo(instanceRoot);
    if (instanceRoot.isEmpty() || !rootInfo.isDir()) {
        setError(error, QStringLiteral("找不到选定的游戏实例。"));
        return false;
    }
    const QString rootAbs = QDir::cleanPath(rootInfo.absoluteFilePath());
    const QString rootCanonical = rootInfo.canonicalFilePath();
    if (rootCanonical.isEmpty() || QDir(rootAbs).isRoot()) {
        setError(error, QStringLiteral("选定的游戏实例不可用。"));
        return false;
    }
    const QFileInfo outputInfo(output);
    if (outputInfo.isSymLink()) {
        setError(error, QStringLiteral("保存位置不能是符号链接：%1").arg(output));
        return false;
    }
    if (outputInfo.exists() && !outputInfo.isFile()) {
        setError(error, QStringLiteral("保存位置不是普通文件：%1").arg(output));
        return false;
    }
    const QFileInfo outputParent(outputInfo.absolutePath());
    if (!outputParent.isDir()) {
        setError(error, QStringLiteral("保存位置所在目录不存在：%1").arg(outputParent.absoluteFilePath()));
        return false;
    }
    const QString outputAbs = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString outputCanonical = outputInfo.exists() ? outputInfo.canonicalFilePath() : QString();

    // ---- 校验勾选路径：安全、不重复、不重叠，且不直接选中启动器敏感内容 ----
    QStringList selectedKeys;
    for (const QString &raw : paths) {
        if (!safePath(raw)) {
            setError(error, QStringLiteral("导出路径不安全：%1").arg(raw));
            return false;
        }
        const QString key = archiveKey(raw);
        for (const QString &previous : std::as_const(selectedKeys)) {
            if (key == previous || key.startsWith(previous + QLatin1Char('/'))
                || previous.startsWith(key + QLatin1Char('/'))) {
                setError(error, QStringLiteral("导出路径重复或重叠：%1").arg(raw));
                return false;
            }
        }
        selectedKeys.append(key);
        // 显式选中的路径里任何一段属于启动器内部/账号/凭据/日志目录或文件都直接拒绝；
        // 勾选普通目录时，内部这些名称由 walk() 跳过。
        for (const QString &segment : raw.split(QLatin1Char('/'))) {
            if (isSensitiveTopLevel(segment.toLower())) {
                setError(error, QStringLiteral("不能导出启动器内部、账号、凭据或日志内容：%1").arg(raw));
                return false;
            }
        }
    }

    // ---- 收集要写入的内容（先全部校验，再开始写临时文件） ----
    ExportCollector collector;
    collector.root = rootAbs;
    collector.rootCanonical = rootCanonical;
    collector.outputAbs = outputAbs;
    collector.outputCanonical = outputCanonical;
    collector.remotePaths = remotePaths;
    for (const QString &raw : paths) {
        if (ctx.cancelled()) { setError(error, QStringLiteral("已取消")); return false; }
        if (!collector.take(raw)) {
            setError(error, collector.error.isEmpty() ? QStringLiteral("无法收集导出内容：%1").arg(raw)
                                                      : collector.error);
            return false;
        }
    }
    std::sort(collector.entries.begin(), collector.entries.end(),
              [](const ExportEntry &a, const ExportEntry &b) { return a.archivePath < b.archivePath; });

    // ---- 组装最终条目：元数据在前，data/ 在后 ----
    QList<ExportEntry> items;
    const QDateTime now = QDateTime::currentDateTime();
    auto metadata = [&](const QString &archivePath, const QByteArray &content) {
        ExportEntry entry;
        entry.kind = ExportKind::Meta;
        entry.archivePath = archivePath;
        entry.content = content;
        entry.size = content.size();
        entry.mode = 0644;
        if (now.isValid()) {
            entry.mtimeSecs = now.toSecsSinceEpoch();
            entry.mtimeNsec = now.time().msec() * 1000000;
        }
        items.append(entry);
    };
    {
        QString text;
        text += QStringLiteral("minecraft=") + minecraft + QLatin1Char('\n');
        text += QStringLiteral("loader=") + loader + QLatin1Char('\n');
        text += QStringLiteral("loaderVersion=") + loaderVersion + QLatin1Char('\n');
        metadata(QStringLiteral("game.txt"), text.toUtf8());
    }
    {
        QString text;
        text += QStringLiteral("name=") + name + QLatin1Char('\n');
        text += QStringLiteral("icon=") + icon + QLatin1Char('\n');
        text += QStringLiteral("description=") + escapeDescription(manifest.description) + QLatin1Char('\n');
        metadata(QStringLiteral("name.txt"), text.toUtf8());
    }
    metadata(QStringLiteral("version.txt"), (version + QLatin1Char('\n')).toUtf8());
    // mods.txt 始终写出：没有远程模组时是零字节文件。
    {
        const QByteArray modsText = modLines.isEmpty()
            ? QByteArray()
            : (modLines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
        metadata(QStringLiteral("mods.txt"), modsText);
    }
    {
        ExportEntry entry;
        entry.kind = ExportKind::Directory;
        entry.archivePath = QStringLiteral("data");
        entry.mode = 0755;
        if (now.isValid()) {
            entry.mtimeSecs = now.toSecsSinceEpoch();
            entry.mtimeNsec = now.time().msec() * 1000000;
        }
        items.append(entry);
    }
    items += collector.entries;

    qint64 total = 0;
    for (const ExportEntry &item : std::as_const(items)) {
        if (item.kind != ExportKind::Directory) total += item.size;
    }

    // ---- 写入同目录临时文件，成功后原子替换输出 ----
    QSaveFile outputFile(output);
    if (!outputFile.open(QIODevice::WriteOnly)) {
        setError(error, QStringLiteral("无法写入导出文件 %1：%2").arg(output, outputFile.errorString()));
        return false;
    }
    Utf8LocaleGuard locale;
    archive *writer = archive_write_new();
    if (!writer) {
        outputFile.cancelWriting();
        setError(error, QStringLiteral("无法初始化压缩器。"));
        return false;
    }
    auto failWrite = [&](const QString &message) {
        outputFile.cancelWriting();
        archive_write_free(writer);
        writer = nullptr;
        setError(error, message);
        return false;
    };
    if (archive_write_set_format_7zip(writer) != ARCHIVE_OK)
        return failWrite(QStringLiteral("无法配置 7z 格式：%1").arg(archiveError(writer)));
    if (archive_write_set_options(writer, "compression=lzma2") != ARCHIVE_OK
        || archive_write_set_options(writer, "compression-level=9") != ARCHIVE_OK)
        return failWrite(QStringLiteral("无法配置 LZMA2 高压缩：%1").arg(archiveError(writer)));
    if (archive_write_open2(writer, &outputFile, saveOpen, saveWrite, saveClose, nullptr) != ARCHIVE_OK)
        return failWrite(QStringLiteral("无法写入导出文件：%1").arg(archiveError(writer)));

    qint64 done = 0;
    auto report = [&](const QString &path) {
        if (ctx.progress) ctx.progress(QStringLiteral("正在压缩 %1").arg(path), done, total);
    };
    for (const ExportEntry &item : std::as_const(items)) {
        if (ctx.cancelled()) return failWrite(QStringLiteral("已取消"));
        if (item.kind != ExportKind::Directory) report(item.archivePath);
        archive_entry *entry = archive_entry_new();
        if (!entry) return failWrite(QStringLiteral("内存不足，无法继续压缩。"));
        const QByteArray pathUtf8 = item.archivePath.toUtf8();
        archive_entry_set_pathname_utf8(entry, pathUtf8.constData());
        archive_entry_set_mtime(entry, time_t(item.mtimeSecs), long(item.mtimeNsec));
        archive_entry_set_perm(entry, mode_t(item.mode));
        if (item.kind == ExportKind::Directory) {
            archive_entry_set_filetype(entry, AE_IFDIR);
            archive_entry_set_size(entry, 0);
        } else {
            archive_entry_set_filetype(entry, AE_IFREG);
            archive_entry_set_size(entry, item.size);
        }
        int rc = archive_write_header(writer, entry);
        if (rc != ARCHIVE_OK) {
            const QString detail = archiveError(writer);
            archive_entry_free(entry);
            return failWrite(QStringLiteral("无法写入 %1：%2").arg(item.archivePath, detail));
        }
        if (item.kind == ExportKind::Meta) {
            if (item.size > 0) {
                const la_ssize_t put = archive_write_data(writer, item.content.constData(), size_t(item.size));
                if (put != item.size) {
                    const QString detail = archiveError(writer);
                    archive_entry_free(entry);
                    return failWrite(QStringLiteral("无法写入 %1：%2").arg(item.archivePath, detail));
                }
                done += item.size;
                report(item.archivePath);
            }
        } else if (item.kind == ExportKind::File) {
            QFile input(item.sourcePath);
            if (!input.open(QIODevice::ReadOnly)) {
                const QString detail = input.errorString();
                archive_entry_free(entry);
                return failWrite(QStringLiteral("无法读取文件 %1：%2").arg(item.archivePath, detail));
            }
            const qint64 expected = item.size;
            qint64 fed = 0;
            bool dataOk = true;
            QString detail;
            while (true) {
                if (ctx.cancelled()) {
                    archive_entry_free(entry);
                    return failWrite(QStringLiteral("已取消"));
                }
                const QByteArray chunk = input.read(kChunkSize);
                if (chunk.isEmpty()) break;
                const la_ssize_t put = archive_write_data(writer, chunk.constData(), size_t(chunk.size()));
                if (put != la_ssize_t(chunk.size())) {
                    dataOk = false;
                    detail = archiveError(writer);
                    break;
                }
                fed += chunk.size();
                done += chunk.size();
                report(item.archivePath);
                if (fed > expected) {
                    dataOk = false;
                    detail = QStringLiteral("文件在导出期间变大");
                    break;
                }
            }
            const bool readFailed = input.error() != QFileDevice::NoError;
            const QString readDetail = input.errorString();
            if (!dataOk || readFailed || fed != expected) {
                archive_entry_free(entry);
                return failWrite(QStringLiteral("无法完整读取文件 %1（文件可能在导出期间被修改）：%2")
                                     .arg(item.archivePath, dataOk ? readDetail : detail));
            }
        }
        archive_entry_free(entry);
    }
    if (ctx.progress) ctx.progress(QStringLiteral("正在完成压缩包…"), total, total);
    const int closeResult = archive_write_close(writer);
    const QString closeDetail = closeResult == ARCHIVE_OK ? QString() : archiveError(writer);
    archive_write_free(writer);
    writer = nullptr;
    if (closeResult != ARCHIVE_OK) {
        outputFile.cancelWriting();
        setError(error, QStringLiteral("无法完成压缩包：%1").arg(closeDetail));
        return false;
    }
    if (!outputFile.commit()) {
        setError(error, QStringLiteral("无法保存导出文件 %1：%2").arg(output, outputFile.errorString()));
        return false;
    }
    setError(error, QString());
    return true;
}

} // namespace packs
