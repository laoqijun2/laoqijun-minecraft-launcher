#include "packarchive.h"
#include "i18n.h"

#include <archive.h>
#include <archive_entry.h>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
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
constexpr qint64 kMaxPatchBytes = 1LL * 1024 * 1024 * 1024;
constexpr int kMaxComponentPlanBytes = 256 * 1024;
constexpr int kMaxComponentPatches = 512;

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
    return text && *text ? QString::fromUtf8(text) : i18n::text("packio.archive.unknownError");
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
            QStringLiteral(".lqj-patches"),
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

// 游戏本体的共享位置（原版核心、依赖库、资源）不能作为普通文件随包，和 parse() 的 usableTarget 一致。
bool isReservedTopLevel(const QString &nameLower)
{
    return nameLower == QStringLiteral("versions") || nameLower == QStringLiteral("libraries")
        || nameLower == QStringLiteral("assets");
}

// OptiFine 二进制（小写文件名）：安装包 OptiFine_<版本>_<构建>.jar、Forge/NeoForge 组合的受管模组
// OptiFine-<版本>_<构建>.jar，以及把同一文件改名成 *.jar.disabled（组件管理器禁用受管模组的方式）。
// 只有带 .jar 的名字（或去掉 .jar 后仍带 OptiFine 版本形态的 .disabled 改名）才算二进制；
// config/optifine、resourcepacks/<包>/optifine 这类配置与资源目录、普通模组不会被误伤。
bool isOptiFineName(const QString &nameLower)
{
    if (!nameLower.contains(QStringLiteral("optifine"))) return false;
    if (nameLower.contains(QStringLiteral(".jar"))) return true;
    QString base = nameLower;
    while (base.endsWith(QStringLiteral(".disabled"))) base.chop(9);
    if (base == nameLower) return false;
    if (base.contains(QStringLiteral(".jar"))) return true;
    if (base == QStringLiteral("optifine")) return true;
    static const QRegularExpression versioned(QStringLiteral("^(preview_)?optifine[-_]\\d"));
    return versioned.match(base).hasMatch();
}

// 原版核心/服务端 JAR 的典型文件名（小写）：minecraft.jar、client.jar 等固定名称，
// 以及 1.20.1.jar、1.20.1-client.jar、minecraft-1.20.1.jar、23w45a.jar 这类版本 JAR。
// minecraftLower 非空时，再按当前游戏版本拦下对应的客户端/服务端 JAR。改名成 *.disabled 同样拦截。
bool isVanillaCoreName(const QString &nameLower, const QString &minecraftLower)
{
    QString base = nameLower;
    while (base.endsWith(QStringLiteral(".disabled"))) base.chop(9);
    static const QSet<QString> fixed = {
        QStringLiteral("minecraft.jar"), QStringLiteral("client.jar"), QStringLiteral("vanilla.jar"),
        QStringLiteral("minecraft-client.jar"), QStringLiteral("client-minecraft.jar"),
        QStringLiteral("server.jar"), QStringLiteral("minecraft-server.jar"),
        QStringLiteral("minecraft_client.jar"), QStringLiteral("minecraft_server.jar"),
        QStringLiteral("client_minecraft.jar"),
    };
    if (fixed.contains(base)) return true;
    static const QRegularExpression versionJar(QStringLiteral(
        "^(?:(?:minecraft|client|server|vanilla)(?:[-_](?:minecraft|client|server))?[-_])?"
        "(?:\\d+(?:\\.\\d+){1,3}|\\d{2}w\\d{2}[a-z])"
        "(?:[-_][a-z0-9._-]+)?\\.jar$"));
    if (versionJar.match(base).hasMatch()) return true;
    const QString mc = minecraftLower.trimmed();
    if (!mc.isEmpty()) {
        for (const QString &suffix : {QStringLiteral(".jar"), QStringLiteral("-client.jar"),
                                      QStringLiteral("_client.jar"), QStringLiteral("-server.jar"),
                                      QStringLiteral("_server.jar"), QStringLiteral("-minecraft.jar"),
                                      QStringLiteral("_minecraft.jar")}) {
            if (base == mc + suffix) return true;
        }
        for (const QString &prefix : {QStringLiteral("minecraft-"), QStringLiteral("minecraft_"),
                                      QStringLiteral("client-"), QStringLiteral("client_"),
                                      QStringLiteral("vanilla-"), QStringLiteral("vanilla_"),
                                      QStringLiteral("server-"), QStringLiteral("server_")}) {
            if (base == prefix + mc + QStringLiteral(".jar")
                || base == prefix + mc + QStringLiteral("-client.jar"))
                return true;
        }
    }
    return false;
}

// 随包补丁的来源文件名：敏感文件、OptiFine 二进制和探针都不能作为补丁来源。
bool isForbiddenPatchSourceName(const QString &nameLower)
{
    return isSensitiveTopLevel(nameLower) || isOptiFineName(nameLower)
        || nameLower.contains(QStringLiteral("probe"));
}

bool validComponentHash(const QString &value)
{
    if (value.size() != 64) return false;
    for (const QChar ch : value) {
        const ushort u = ch.unicode();
        if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f'))) return false;
    }
    return true;
}

// lwjgl / optiFine 的组件值：只允许版本或标识令牌，不能是 URL、绝对路径、命令或 Java 参数。
bool validComponentToken(const QString &value)
{
    if (value.isEmpty() || value.size() > 128) return false;
    for (int i = 0; i < value.size(); ++i) {
        const ushort u = value.at(i).unicode();
        const bool alpha = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
        const bool digit = u >= '0' && u <= '9';
        if (alpha || digit) continue;
        if (i > 0 && (u == '.' || u == '_' || u == '+' || u == '~' || u == '-')) continue;
        return false;
    }
    return true;
}

// 补丁 / 替换 JAR 的“纯文件名”：单段 JAR 文件名，不含路径、URL 或命令样字符。
// 与 instances.cpp 的 safeComponentFileName 保持同一尺度：允许空格、括号、加号等常见的
// 真实模组文件名与中文名；拒绝路径分隔符、穿越片段、URL/命令元字符与控制字符。
bool validComponentName(const QString &name)
{
    if (name.size() == 0 || name.toUtf8().size() > 255) return false;
    if (name.trimmed() != name) return false;
    if (!name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive)) return false;
    if (name == QStringLiteral(".") || name == QStringLiteral("..")) return false;
    if (name.contains(QStringLiteral("..")) || name.contains(QLatin1Char('/'))
        || name.contains(QLatin1Char('\\')))
        return false;
    if (!safePath(name)) return false;
    static const QString forbidden = QStringLiteral(";&$`|<>\"?:*\\/");
    for (const QChar ch : name) {
        if (!ch.isPrint()) return false;
        if (ch.unicode() < 0x80 && forbidden.contains(ch)) return false;
    }
    return true;
}

// 这些文件不能作为随包补丁分发：OptiFine 二进制、探针、原版核心。
bool forbiddenBundleName(const QString &nameLower, const QString &minecraftLower)
{
    if (isOptiFineName(nameLower)) return true;
    if (nameLower.contains(QStringLiteral("probe"))) return true;
    return isVanillaCoreName(nameLower, minecraftLower);
}

bool hasWhitespaceOutsideJsonStrings(const QString &text)
{
    bool inString = false;
    bool escaped = false;
    for (const QChar ch : text) {
        if (inString) {
            if (escaped) { escaped = false; continue; }
            if (ch == QLatin1Char('\\')) { escaped = true; continue; }
            if (ch == QLatin1Char('"')) inString = false;
            continue;
        }
        if (ch == QLatin1Char('"')) { inString = true; continue; }
        if (ch.isSpace()) return true;
    }
    return false;
}

QString jsonQuote(const QString &value)
{
    QString out;
    out.reserve(value.size() + 2);
    out += QLatin1Char('"');
    for (const QChar ch : value) {
        const ushort u = ch.unicode();
        switch (u) {
        case '"': out += QStringLiteral("\\\""); break;
        case '\\': out += QStringLiteral("\\\\"); break;
        case '\b': out += QStringLiteral("\\b"); break;
        case '\f': out += QStringLiteral("\\f"); break;
        case '\n': out += QStringLiteral("\\n"); break;
        case '\r': out += QStringLiteral("\\r"); break;
        case '\t': out += QStringLiteral("\\t"); break;
        default:
            if (u < 0x20) out += QStringLiteral("\\u%1").arg(u, 4, 16, QLatin1Char('0'));
            else out += ch;
        }
    }
    out += QLatin1Char('"');
    return out;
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
    if (archivePath.isEmpty()) { setError(error, i18n::text("packio.archive.unpack.missingArchive")); return false; }
    if (root.isEmpty()) { setError(error, i18n::text("packio.archive.unpack.missingTarget")); return false; }
    if (ctx.cancelled()) { setError(error, i18n::text("packio.archive.cancelled")); return false; }
    const QFileInfo archiveInfo(archivePath);
    if (!archiveInfo.isFile()) { setError(error, i18n::text("packio.archive.unpack.archiveNotFound").arg(archivePath)); return false; }
    const QFileInfo rootInfo(root);
    if (rootInfo.exists() && !rootInfo.isDir()) {
        setError(error, i18n::text("packio.archive.unpack.targetNotDirectory").arg(root));
        return false;
    }
    if (!rootInfo.exists() && !QDir().mkpath(root)) {
        setError(error, i18n::text("packio.archive.unpack.createTargetFailed").arg(root));
        return false;
    }
    const QString rootAbs = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
    if (rootAbs.isEmpty() || QDir(rootAbs).isRoot()) {
        setError(error, i18n::text("packio.archive.unpack.rootTargetRejected"));
        return false;
    }
    const QFileInfo cleanRoot(rootAbs);
    if (cleanRoot.isSymLink() && cleanRoot.isDir()) {
        // 目标目录本身可以是符号链接（例如 /tmp 指向 /private/tmp），只拒绝其内部的链接。
    }
    if (!QDir(rootAbs).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                                 | QDir::NoDotAndDotDot).isEmpty()) {
        setError(error, i18n::text("packio.archive.unpack.targetNotEmpty").arg(root));
        return false;
    }

    Utf8LocaleGuard locale;
    std::unique_ptr<archive, ReadCloser> reader(archive_read_new());
    if (!reader) { setError(error, i18n::text("packio.archive.unpack.readerInitFailed")); return false; }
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
        setError(error, i18n::text("packio.archive.unpack.unsupportedWithDetail").arg(detail));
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
        if (ctx.progress) ctx.progress(i18n::text("packio.archive.unpack.progress").arg(name), done, 0);
    };

    QByteArray buffer(kChunkSize, Qt::Uninitialized);
    archive_entry *entry = nullptr;
    int rc = ARCHIVE_OK;
    while (true) {
        if (ctx.cancelled()) { cleanup(); setError(error, i18n::text("packio.archive.cancelled")); return false; }
        rc = archive_read_next_header(reader.get(), &entry);
        if (rc == ARCHIVE_EOF) break;
        if (rc != ARCHIVE_OK) {
            const QString detail = archiveError(reader.get());
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.corruptArchive").arg(detail));
            return false;
        }
        const int format = archive_format(reader.get());
        if (!formatChecked) {
            formatChecked = true;
            const int base = format & ARCHIVE_FORMAT_BASE_MASK;
            formatSupported = base == ARCHIVE_FORMAT_ZIP || base == ARCHIVE_FORMAT_7ZIP;
            if (!formatSupported) {
                cleanup();
                setError(error, i18n::text("packio.archive.unpack.unsupported"));
                return false;
            }
        }

        ++entryCount;
        if (entryCount > limits.maxEntries) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.tooManyEntries").arg(limits.maxEntries));
            return false;
        }

        QString name = entryPath(entry);
        const QString displayName = name.isEmpty() ? i18n::text("packio.archive.unpack.unknownPath") : name;
        const auto filetype = archive_entry_filetype(entry);
        if (archive_entry_symlink(entry) != nullptr || archive_entry_hardlink(entry) != nullptr
            || filetype == AE_IFLNK) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.linkEntryRejected").arg(displayName));
            return false;
        }
        const bool directory = filetype == AE_IFDIR || (filetype == 0 && name.endsWith(QLatin1Char('/')));
        if (!directory && filetype != 0 && filetype != AE_IFREG) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.unsupportedEntryType").arg(displayName));
            return false;
        }
        if (directory && name.endsWith(QLatin1Char('/'))) name.chop(1);
        if (!safePath(name)) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.unsafePathRejected").arg(displayName));
            return false;
        }
        const QString key = archiveKey(name);
        if (seen.contains(key)) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.duplicatePath").arg(name));
            return false;
        }
        seen.insert(key);
        const QString target = rootAbs + QLatin1Char('/') + name;

        if (directory) {
            const QFileInfo info(target);
            if (info.isSymLink()) {
                cleanup();
                setError(error, i18n::text("packio.archive.unpack.targetSymlink").arg(name));
                return false;
            }
            if (info.exists()) {
                if (!info.isDir()) {
                    cleanup();
                    setError(error, i18n::text("packio.archive.unpack.pathConflict").arg(name));
                    return false;
                }
            } else {
                QString bad;
                if (!ensureParents(rootAbs, name, &createdDirs, &bad)) {
                    cleanup();
                    setError(error, i18n::text("packio.archive.unpack.pathConflictOrLink").arg(bad));
                    return false;
                }
                if (!QDir().mkdir(target)) {
                    cleanup();
                    setError(error, i18n::text("packio.archive.unpack.createDirectoryFailed").arg(name));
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
                setError(error, i18n::text("packio.archive.unpack.entrySizeInvalid").arg(name));
                return false;
            }
            if (declared > limits.maxEntryBytes) {
                cleanup();
                setError(error, i18n::text("packio.archive.unpack.entryTooLarge").arg(name));
                return false;
            }
            if (declared > limits.maxTotalBytes - totalDeclared) {
                cleanup();
                setError(error, i18n::text("packio.archive.unpack.totalSizeExceeded"));
                return false;
            }
            totalDeclared += declared;
        }
        QString bad;
        if (!ensureParents(rootAbs, name, &createdDirs, &bad)) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.pathConflictOrLink").arg(bad));
            return false;
        }
        const QFileInfo targetInfo(target);
        if (targetInfo.isSymLink() || targetInfo.exists()) {
            cleanup();
            setError(error, i18n::text("packio.archive.unpack.duplicateOrConflict").arg(name));
            return false;
        }
        QFile output(target);
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            cleanup();
            setError(error, i18n::text("packio.archive.writeFailed").arg(name, output.errorString()));
            return false;
        }
        createdFiles.append(target);
        qint64 entryWritten = 0;
        bool ok = true;
        QString failure;
        while (true) {
            if (ctx.cancelled()) { ok = false; failure = i18n::text("packio.archive.cancelled"); break; }
            const la_ssize_t got = archive_read_data(reader.get(), buffer.data(), size_t(buffer.size()));
            if (got == 0) break;
            if (got < 0) {
                ok = false;
                failure = i18n::text("packio.archive.unpack.dataCorrupt").arg(archiveError(reader.get()));
                break;
            }
            entryWritten += got;
            totalWritten += got;
            if (entryWritten > limits.maxEntryBytes) {
                ok = false;
                failure = i18n::text("packio.archive.unpack.entryTooLarge").arg(name);
                break;
            }
            if (totalWritten > limits.maxTotalBytes) {
                ok = false;
                failure = i18n::text("packio.archive.unpack.totalSizeExceeded");
                break;
            }
            const qint64 put = output.write(buffer.constData(), got);
            if (put != got) {
                ok = false;
                failure = i18n::text("packio.archive.writeStreamFailed").arg(name, output.errorString());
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
            setError(error, i18n::text("packio.archive.writeStreamFailed").arg(name, detail));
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
            setError(error, i18n::text("packio.archive.unpack.unsupported"));
            return false;
        }
    }

    // 目录权限最后从深到浅设置：先设只读权限会挡住后续子文件写入。
    for (int i = dirProperties.size() - 1; i >= 0; --i) {
        const auto &item = dirProperties.at(i);
        QFile::setPermissions(item.path, permissionsFromMode(item.mode));
    }
    if (ctx.progress) ctx.progress(i18n::text("packio.archive.unpack.completed"), totalWritten, totalWritten);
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
    QSet<QString> blockedPaths; // 替换 JAR / OptiFine 等组件专用文件不能随包
    QString minecraft;        // 当前游戏版本，用于识别客户端 JAR
    QString replacementHash;  // 组件声明里的替换 JAR SHA256；同内容文件不能借 data/ 或补丁随包
    QList<ExportEntry> entries;
    QSet<QString> dataKeys;
    QString error;
    bool exactSnapshot = false;   // 精确快照模式：只写预览确认的叶与空目录项，不扫描/递归目录
    QSet<QString> exactEmptyDirs; // 允许写成空目录项的相对路径键；其余路径必须是普通文件

    static QString keyOf(const QString &path)
    {
        return path.normalized(QString::NormalizationForm_C).toCaseFolded();
    }

    // 精确快照：路径每一级祖先都必须是实例根下的普通目录（不能是符号链接），叶本身另行校验。
    bool ancestorsPlainDirs(const QString &relative) const
    {
        QString current = root;
        const auto parts = relative.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (int i = 0; i + 1 < parts.size(); ++i) {
            current += QLatin1Char('/') + parts.at(i);
            const QFileInfo info(current);
            if (info.isSymLink() || !info.isDir()) return false;
        }
        return true;
    }

    bool isOutput(const QString &full, const QString &canonical) const
    {
        if (!outputCanonical.isEmpty() && !canonical.isEmpty()
            && samePath(outputCanonical, canonical))
            return true;
        return !outputAbs.isEmpty() && samePath(QDir::cleanPath(full), outputAbs);
    }

    bool isReplacementCopy(const QString &canonical) const
    {
        if (replacementHash.isEmpty()) return false;
        QFile file(canonical);
        QCryptographicHash hashOf(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !hashOf.addData(&file)) return false;
        return QString::fromLatin1(hashOf.result().toHex()) == replacementHash;
    }

    bool addFile(const QString &relative, const QString &full, const QFileInfo &info,
                 bool explicitSelection)
    {
        const QString key = keyOf(relative);
        if (remotePaths.contains(key)) return true; // 远程模组只记入 mods.txt
        if (blockedPaths.contains(key)) return true; // 组件专用文件不能随包
        if (dataKeys.contains(key)) {
            error = i18n::text("packio.archive.export.duplicatePath").arg(relative);
            return false;
        }
        if (info.isSymLink()) {
            error = i18n::text("packio.archive.export.containsSymlink").arg(relative);
            return false;
        }
        const QString canonical = info.canonicalFilePath();
        if (canonical.isEmpty() || !isUnder(canonical, rootCanonical)) {
            error = i18n::text("packio.archive.export.pathUnreadable").arg(relative);
            return false;
        }
        if (isOutput(full, canonical)) return true; // 不把输出文件自身打进包里
        if (isReplacementCopy(canonical)) {
            // 与已声明的替换 JAR 内容相同（文件名可以不同）：不能借普通文件重复分发替换 JAR。
            if (explicitSelection) {
                error = i18n::text("packio.archive.export.replacementSameContentRejected").arg(relative);
                return false;
            }
            return true; // 目录中跳过，与组件专用文件一致
        }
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
            error = i18n::text("packio.archive.export.duplicatePath").arg(relative);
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
            error = i18n::text("packio.archive.export.directoryTooDeep").arg(relative);
            return false;
        }
        const QString full = root + QLatin1Char('/') + relative;
        const QFileInfo info(full);
        if (!info.isDir() || info.isSymLink()) {
            error = i18n::text("packio.archive.export.readDirectoryFailed").arg(relative);
            return false;
        }
        if (!info.isReadable()) {
            error = i18n::text("packio.archive.export.readDirectoryFailed").arg(relative);
            return false;
        }
        if (!addDirectory(relative, full, info)) return false;
        const QDir dir(full);
        const QFileInfoList children = dir.entryInfoList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &child : children) {
            const QString name = child.fileName();
            const QString childRelative = relative + QLatin1Char('/') + name;
            if (child.isSymLink()) {
                error = i18n::text("packio.archive.export.containsSymlink").arg(childRelative);
                return false;
            }
            const QString childKey = keyOf(childRelative);
            if (blockedPaths.contains(childKey)) continue;
            if (!exportablePathFor(childRelative, minecraft)) continue; // 敏感/内部/保留区/OptiFine/核心等名称递归跳过
            if (child.isDir()) {
                if (!walk(childRelative, depth + 1)) return false;
            } else if (child.isFile()) {
                if (!addFile(childRelative, child.filePath(), child, false)) return false;
            } else {
                error = i18n::text("packio.archive.export.unsupportedFileType").arg(childRelative);
                return false;
            }
            if (entries.size() > kMaxExportEntries) {
                error = i18n::text("packio.archive.export.tooManyEntries");
                return false;
            }
        }
        return true;
    }

    bool take(const QString &relative)
    {
        const QString full = root + QLatin1Char('/') + relative;
        const QFileInfo info(full);
        if (exactSnapshot) {
            // 精确快照：paths 只来自预览确认的叶与空目录；绝不枚举或递归目录。
            // 叶文件必须仍是普通文件，空目录必须仍是目录并只写空目录项；类型/存在性变化、
            // 符号链接与越界祖先一律拒绝，避免把预览后新增的内容带进包。
            if (info.isSymLink()) {
                error = i18n::text("packio.archive.export.containsSymlink").arg(relative);
                return false;
            }
            if (!ancestorsPlainDirs(relative)) {
                error = i18n::text("packio.archive.export.pathViaSymlinkOrUnavailable").arg(relative);
                return false;
            }
            const QString key = keyOf(relative);
            if (exactEmptyDirs.contains(key)) {
                if (!info.exists()) {
                    error = i18n::text("packio.archive.export.directoryMissing").arg(relative);
                    return false;
                }
                if (!info.isDir()) {
                    error = i18n::text("packio.archive.export.emptyDirectoryChanged").arg(relative);
                    return false;
                }
                return addDirectory(relative, full, info); // 只写空目录项：不扫描、不递归
            }
            if (!info.exists()) {
                error = i18n::text("packio.archive.export.contentMissing").arg(relative);
                return false;
            }
            if (!info.isFile()) {
                error = i18n::text("packio.archive.export.fileChanged").arg(relative);
                return false;
            }
            if (!exportablePathFor(relative, minecraft) || blockedPaths.contains(key)
                || remotePaths.contains(key))
                return true;
            return addFile(relative, full, info, true);
        }
        if (!info.exists()) {
            error = i18n::text("packio.archive.export.contentMissing").arg(relative);
            return false;
        }
        if (info.isDir()) return walk(relative, 0);
        if (info.isFile()) {
            if (!exportablePathFor(relative, minecraft) || blockedPaths.contains(keyOf(relative)))
                return true;
            return addFile(relative, full, info, true);
        }
        error = i18n::text("packio.archive.export.fileTypeUnsupported").arg(relative);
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

bool exportablePath(const QString &relative)
{
    return exportablePathFor(relative, QString());
}

bool exportablePathFor(const QString &relative, const QString &minecraft)
{
    if (!safePath(relative)) return false;
    const QString minecraftLower = minecraft.trimmed().toLower();
    const QStringList parts = relative.split(QLatin1Char('/'));
    for (int i = 0; i < parts.size(); ++i) {
        const QString lower = parts.at(i).toLower();
        if (i == 0 && isReservedTopLevel(lower)) return false;
        if (isSensitiveTopLevel(lower)) return false;
        if (isOptiFineName(lower)) return false;
        if (isVanillaCoreName(lower, minecraftLower)) return false;
    }
    return true;
}

bool normalizeComponentPlan(const QString &raw, const QString &minecraft, QString *normalized,
                            QString *error)
{
    if (normalized) normalized->clear();
    if (error) error->clear();
    auto fail = [&](const QString &message) -> bool {
        if (error) *error = message;
        if (normalized) normalized->clear();
        return false;
    };
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return true;
    if (trimmed.toUtf8().size() > kMaxComponentPlanBytes)
        return fail(i18n::text("packio.archive.component.tooLong"));
    for (const QChar ch : trimmed) {
        const ushort u = ch.unicode();
        if (u == 0 || u == 0x0a || u == 0x0d)
            return fail(i18n::text("packio.archive.component.singleLineJsonRequired"));
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(trimmed.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return fail(i18n::text("packio.archive.component.invalidJson"));
    const QJsonObject object = document.object();
    static const QSet<QString> allowedKeys = {
        QStringLiteral("schema"), QStringLiteral("lwjgl"), QStringLiteral("optiFine"),
        QStringLiteral("patches"), QStringLiteral("replacement"),
    };
    for (const QString &key : object.keys()) {
        if (!allowedKeys.contains(key))
            return fail(i18n::text("packio.archive.component.unknownComponent").arg(key));
    }

    struct Patch {
        QString hash, name;
        bool hasEnabled = false, enabled = true;
        bool hasBundled = false, bundled = false;
    };
    bool hasSchema = false;
    bool hasLwjgl = false, hasOptiFine = false, hasPatches = false;
    QString lwjgl, optiFine;
    QList<Patch> patches;
    bool hasReplacement = false;
    QString replacementHash, replacementName;
    bool replacementHasEnabled = false, replacementEnabled = true;
    bool hashesLower = true;
    QSet<QString> componentNames;

    const QJsonValue schemaValue = object.value(QStringLiteral("schema"));
    if (!schemaValue.isUndefined() && !schemaValue.isNull()) {
        if (!schemaValue.isDouble() || schemaValue.toDouble() != 1.0)
            return fail(i18n::text("packio.archive.component.schemaInteger"));
        hasSchema = true;
    }

    const QString minecraftLower = minecraft.trimmed().toLower();
    auto readToken = [&](const QString &key, bool *present, QString *out) -> bool {
        const QJsonValue value = object.value(key);
        if (value.isUndefined() || value.isNull()) return true;
        if (!value.isString()) return fail(i18n::text("packio.archive.component.valueMustBeString").arg(key));
        const QString text = value.toString();
        if (text.isEmpty()) return true;
        if (!validComponentToken(text))
            return fail(i18n::text("packio.archive.component.invalidValue").arg(key));
        *present = true;
        *out = text;
        return true;
    };
    if (!readToken(QStringLiteral("lwjgl"), &hasLwjgl, &lwjgl)) return false;
    if (!readToken(QStringLiteral("optiFine"), &hasOptiFine, &optiFine)) return false;

    const QJsonValue patchesValue = object.value(QStringLiteral("patches"));
    if (!patchesValue.isUndefined() && !patchesValue.isNull()) {
        if (!patchesValue.isArray()) return fail(i18n::text("packio.archive.component.patchesMustBeArray"));
        const QJsonArray array = patchesValue.toArray();
        if (array.size() > kMaxComponentPatches) return fail(i18n::text("packio.archive.component.tooManyPatches"));
        hasPatches = true;
        QSet<QString> hashSeen;
        for (const QJsonValue &item : array) {
            if (!item.isObject()) return fail(i18n::text("packio.archive.component.patchMustBeObject"));
            const QJsonObject patchObject = item.toObject();
            for (const QString &key : patchObject.keys()) {
                if (key != QStringLiteral("hash") && key != QStringLiteral("name")
                    && key != QStringLiteral("enabled") && key != QStringLiteral("bundled"))
                    return fail(i18n::text("packio.archive.component.unknownPatchField").arg(key));
            }
            Patch patch;
            const QJsonValue hashValue = patchObject.value(QStringLiteral("hash"));
            if (!hashValue.isString()) return fail(i18n::text("packio.archive.component.patchHashMissing"));
            const QString rawHash = hashValue.toString().trimmed();
            if (rawHash != rawHash.toLower()) hashesLower = false;
            patch.hash = rawHash.toLower();
            if (!validComponentHash(patch.hash))
                return fail(i18n::text("packio.archive.component.patchHashInvalid").arg(rawHash));
            const QJsonValue nameValue = patchObject.value(QStringLiteral("name"));
            if (!nameValue.isString()) return fail(i18n::text("packio.archive.component.patchNameMissing"));
            patch.name = nameValue.toString();
            if (!validComponentName(patch.name))
                return fail(i18n::text("packio.archive.component.patchNameInvalid").arg(patch.name));
            const QJsonValue enabledValue = patchObject.value(QStringLiteral("enabled"));
            if (!enabledValue.isUndefined() && !enabledValue.isNull()) {
                if (!enabledValue.isBool()) return fail(i18n::text("packio.archive.component.patchEnabledMustBeBool"));
                patch.hasEnabled = true;
                patch.enabled = enabledValue.toBool();
            }
            const QJsonValue bundledValue = patchObject.value(QStringLiteral("bundled"));
            if (!bundledValue.isUndefined() && !bundledValue.isNull()) {
                if (!bundledValue.isBool()) return fail(i18n::text("packio.archive.component.patchBundledMustBeBool"));
                patch.hasBundled = true;
                patch.bundled = bundledValue.toBool();
            }
            if (patch.bundled && forbiddenBundleName(patch.name.toLower(), minecraftLower))
                return fail(i18n::text("packio.archive.component.patchNotDistributable").arg(patch.name));
            if (hashSeen.contains(patch.hash))
                return fail(i18n::text("packio.archive.component.duplicatePatchHash").arg(patch.hash));
            hashSeen.insert(patch.hash);
            const QString nameKey = patch.name.toLower();
            if (componentNames.contains(nameKey))
                return fail(i18n::text("packio.archive.component.duplicateName").arg(patch.name));
            componentNames.insert(nameKey);
            patches.append(patch);
        }
    }

    const QJsonValue replacementValue = object.value(QStringLiteral("replacement"));
    if (!replacementValue.isUndefined() && !replacementValue.isNull()) {
        if (!replacementValue.isObject()) return fail(i18n::text("packio.archive.component.replacementMustBeObject"));
        const QJsonObject replacementObject = replacementValue.toObject();
        for (const QString &key : replacementObject.keys()) {
            if (key == QStringLiteral("hash") || key == QStringLiteral("name")
                || key == QStringLiteral("enabled"))
                continue;
            if (key == QStringLiteral("bundled"))
                return fail(i18n::text("packio.archive.component.replacementCannotBundle"));
            return fail(i18n::text("packio.archive.component.unknownReplacementField").arg(key));
        }
        hasReplacement = true;
        const QJsonValue hashValue = replacementObject.value(QStringLiteral("hash"));
        if (!hashValue.isString()) return fail(i18n::text("packio.archive.component.replacementHashMissing"));
        const QString rawHash = hashValue.toString().trimmed();
        if (rawHash != rawHash.toLower()) hashesLower = false;
        replacementHash = rawHash.toLower();
        if (!validComponentHash(replacementHash))
            return fail(i18n::text("packio.archive.component.replacementHashInvalid").arg(rawHash));
        const QJsonValue nameValue = replacementObject.value(QStringLiteral("name"));
        if (!nameValue.isString()) return fail(i18n::text("packio.archive.component.replacementNameMissing"));
        replacementName = nameValue.toString();
        if (!validComponentName(replacementName))
            return fail(i18n::text("packio.archive.component.replacementNameInvalid").arg(replacementName));
        if (componentNames.contains(replacementName.toLower()))
            return fail(i18n::text("packio.archive.component.duplicateName").arg(replacementName));
        const QJsonValue enabledValue = replacementObject.value(QStringLiteral("enabled"));
        if (!enabledValue.isUndefined() && !enabledValue.isNull()) {
            if (!enabledValue.isBool()) return fail(i18n::text("packio.archive.component.replacementEnabledMustBeBool"));
            replacementHasEnabled = true;
            replacementEnabled = enabledValue.toBool();
        }
    }

    // 替换 JAR 不能借补丁重复分发：即使补丁不随包，同一 hash 出现在两处也会让“替换 JAR”与“补丁”
    // 的归属含糊；随包补丁更会把替换 JAR 的字节放进保留区，必须拒绝。
    if (hasReplacement) {
        for (const Patch &patch : std::as_const(patches)) {
            if (patch.hash == replacementHash)
                return fail(i18n::text("packio.archive.component.patchReplacementHashDuplicate").arg(replacementHash));
        }
    }

    // 已经是紧凑单行且哈希为小写的声明原样保留，保证往返一致；否则按固定顺序重排为紧凑 JSON。
    if (hashesLower && !hasWhitespaceOutsideJsonStrings(trimmed)) {
        if (normalized) *normalized = trimmed;
        return true;
    }
    QString out = QStringLiteral("{");
    bool firstField = true;
    auto separator = [&]() {
        if (!firstField) out += QLatin1Char(',');
        firstField = false;
    };
    if (hasSchema) { separator(); out += QStringLiteral("\"schema\":1"); }
    if (hasLwjgl) { separator(); out += QStringLiteral("\"lwjgl\":") + jsonQuote(lwjgl); }
    if (hasOptiFine) { separator(); out += QStringLiteral("\"optiFine\":") + jsonQuote(optiFine); }
    if (hasPatches) {
        separator();
        out += QStringLiteral("\"patches\":[");
        for (int i = 0; i < patches.size(); ++i) {
            if (i) out += QLatin1Char(',');
            const Patch &patch = patches.at(i);
            out += QStringLiteral("{\"hash\":") + jsonQuote(patch.hash) + QStringLiteral(",\"name\":")
                + jsonQuote(patch.name);
            if (patch.hasEnabled)
                out += QStringLiteral(",\"enabled\":") + (patch.enabled ? QStringLiteral("true") : QStringLiteral("false"));
            if (patch.hasBundled)
                out += QStringLiteral(",\"bundled\":") + (patch.bundled ? QStringLiteral("true") : QStringLiteral("false"));
            out += QLatin1Char('}');
        }
        out += QLatin1Char(']');
    }
    if (hasReplacement) {
        separator();
        out += QStringLiteral("\"replacement\":{\"hash\":") + jsonQuote(replacementHash)
            + QStringLiteral(",\"name\":") + jsonQuote(replacementName);
        if (replacementHasEnabled)
            out += QStringLiteral(",\"enabled\":") + (replacementEnabled ? QStringLiteral("true") : QStringLiteral("false"));
        out += QLatin1Char('}');
    }
    out += QLatin1Char('}');
    if (normalized) *normalized = out;
    return true;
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
    if (ctx.cancelled()) { setError(error, i18n::text("packio.archive.cancelled")); return false; }
    if (!safePath(source)) {
        setError(error, i18n::text("packio.archive.copy.sourceUnsafe").arg(source));
        return false;
    }
    if (!safePath(target)) {
        setError(error, i18n::text("packio.archive.copy.targetUnsafe").arg(target));
        return false;
    }
    const QFileInfo sourceRootInfo(sourceRoot);
    if (sourceRoot.isEmpty() || !sourceRootInfo.isDir()) {
        setError(error, i18n::text("packio.archive.copy.sourceDirectoryUnavailable").arg(sourceRoot));
        return false;
    }
    if (targetRoot.isEmpty()) {
        setError(error, i18n::text("packio.archive.copy.targetDirectoryUnavailable"));
        return false;
    }
    const QFileInfo targetRootInfo(targetRoot);
    if (targetRootInfo.exists() && !targetRootInfo.isDir()) {
        setError(error, i18n::text("packio.archive.copy.targetDirectoryUnavailableWithPath").arg(targetRoot));
        return false;
    }
    if (!targetRootInfo.exists() && !QDir().mkpath(targetRoot)) {
        setError(error, i18n::text("packio.archive.copy.createTargetDirectoryFailed").arg(targetRoot));
        return false;
    }
    const QString sourceRootAbs = QDir::cleanPath(sourceRootInfo.absoluteFilePath());
    const QString targetRootAbs = QDir::cleanPath(QFileInfo(targetRoot).absoluteFilePath());
    if (QDir(sourceRootAbs).isRoot() || QDir(targetRootAbs).isRoot()) {
        setError(error, i18n::text("packio.archive.copy.rootTargetRejected"));
        return false;
    }
    const QString sourceRootCanonical = QFileInfo(sourceRootAbs).canonicalFilePath();
    const QString targetRootCanonical = QFileInfo(targetRootAbs).canonicalFilePath();
    if (sourceRootCanonical.isEmpty() || targetRootCanonical.isEmpty()) {
        setError(error, i18n::text("packio.archive.copy.directoriesUnavailable"));
        return false;
    }

    QString bad;
    if (componentsHaveSymlink(sourceRootAbs, source, true, &bad)) {
        setError(error, i18n::text("packio.archive.copy.symlinkRejected").arg(bad));
        return false;
    }
    const QString sourcePath = sourceRootAbs + QLatin1Char('/') + source;
    const QFileInfo sourceInfo(sourcePath);
    if (!sourceInfo.exists() || sourceInfo.isSymLink()) {
        setError(error, i18n::text("packio.archive.copy.sourceMissing").arg(source));
        return false;
    }
    if (!sourceInfo.isFile()) {
        setError(error, i18n::text("packio.archive.copy.sourceNotRegularFile").arg(source));
        return false;
    }
    const QString sourceCanonical = sourceInfo.canonicalFilePath();
    if (sourceCanonical.isEmpty() || !isUnder(sourceCanonical, sourceRootCanonical)) {
        setError(error, i18n::text("packio.archive.copy.sourceOutOfBounds").arg(source));
        return false;
    }

    if (componentsHaveSymlink(targetRootAbs, target, false, &bad)) {
        setError(error, i18n::text("packio.archive.copy.targetViaSymlink").arg(bad));
        return false;
    }
    const QString targetPath = targetRootAbs + QLatin1Char('/') + target;
    const QFileInfo targetInfo(targetPath);
    if (targetInfo.isSymLink()) {
        setError(error, i18n::text("packio.archive.copy.overwriteSymlinkRejected").arg(target));
        return false;
    }
    if (targetInfo.exists()) {
        setError(error, i18n::text("packio.archive.copy.targetExists").arg(target));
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
                    setError(error, i18n::text("packio.archive.copy.targetViaSymlink").arg(prefix));
                    return false;
                }
                if (info.exists()) {
                    if (!info.isDir()) {
                        removeCreated({}, createdDirs);
                        setError(error, i18n::text("packio.archive.copy.targetOccupied").arg(prefix));
                        return false;
                    }
                    continue;
                }
                if (!QDir().mkdir(directory)) {
                    removeCreated({}, createdDirs);
                    setError(error, i18n::text("packio.archive.copy.createTargetDirectoryFailed").arg(prefix));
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
        setError(error, i18n::text("packio.archive.copy.targetOutOfBounds").arg(target));
        return false;
    }

    QFile input(sourcePath);
    if (!input.open(QIODevice::ReadOnly)) {
        removeCreated({}, createdDirs);
        setError(error, i18n::text("packio.archive.copy.readSourceFailed").arg(source, input.errorString()));
        return false;
    }
    QFile output(targetPath);
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        removeCreated({}, createdDirs);
        setError(error, i18n::text("packio.archive.writeFailed").arg(target, output.errorString()));
        return false;
    }
    QList<QString> createdFiles{targetPath};
    const qint64 total = input.size();
    qint64 written = 0;
    bool ok = true;
    QString failure;
    auto report = [&](qint64 done) {
        if (ctx.progress) ctx.progress(i18n::text("packio.archive.copy.progress").arg(source), done, total);
    };
    report(0);
    while (ok) {
        if (ctx.cancelled()) { ok = false; failure = i18n::text("packio.archive.cancelled"); break; }
        const QByteArray chunk = input.read(kChunkSize);
        if (chunk.isEmpty()) break;
        qint64 offset = 0;
        while (offset < chunk.size()) {
            const qint64 put = output.write(chunk.constData() + offset, chunk.size() - offset);
            if (put <= 0) {
                ok = false;
                failure = i18n::text("packio.archive.writeStreamFailed").arg(target, output.errorString());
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
        failure = i18n::text("packio.archive.copy.readSourceStreamFailed").arg(source, input.errorString());
    }
    if (ok && written != total) {
        ok = false;
        failure = i18n::text("packio.archive.copy.sourceChanged").arg(source);
    }
    if (ok && !output.flush()) {
        ok = false;
        failure = i18n::text("packio.archive.writeStreamFailed").arg(target, output.errorString());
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
    if (ctx.progress) ctx.progress(i18n::text("packio.archive.copy.completed"), total, total);
    setError(error, QString());
    return true;
}

bool writeLqj(const QString &instanceRoot, const Manifest &manifest, const QStringList &paths,
              const QString &output, const Context &ctx, QString *error)
{
    return writeLqj(instanceRoot, manifest, paths, output, ctx, error, QMap<QString, QString>());
}

bool writeLqj(const QString &instanceRoot, const Manifest &manifest, const QStringList &paths,
              const QString &output, const Context &ctx, QString *error,
              const QMap<QString, QString> &patchFiles)
{
    setError(error, QString());
    if (ctx.cancelled()) { setError(error, i18n::text("packio.archive.cancelled")); return false; }
    if (output.isEmpty()) { setError(error, i18n::text("packio.archive.export.outputRequired")); return false; }

    // ---- 元数据校验 ----
    const QString name = manifest.name.trimmed();
    const QString version = manifest.version.trimmed();
    const QString icon = manifest.icon.trimmed();
    const QString minecraft = manifest.minecraft.trimmed();
    QString loader = manifest.loader.trimmed().toLower();
    if (loader.isEmpty() || loader == QStringLiteral("vanilla")) loader = QStringLiteral("none");
    // 原版整合包按 LQJ 契约不写 loaderVersion；即使调用方传入了残留值也清空。
    const QString loaderVersion = loader == QStringLiteral("none") ? QString() : manifest.loaderVersion.trimmed();
    if (name.isEmpty()) { setError(error, i18n::text("packio.archive.export.nameRequired")); return false; }
    if (version.isEmpty()) { setError(error, i18n::text("packio.archive.export.versionRequired")); return false; }
    if (minecraft.isEmpty()) { setError(error, i18n::text("packio.archive.export.minecraftRequired")); return false; }
    if (hasLineBreakOrNul(name)) { setError(error, i18n::text("packio.archive.export.nameLineBreakRejected")); return false; }
    if (hasLineBreakOrNul(icon)) { setError(error, i18n::text("packio.archive.export.iconLineBreakRejected")); return false; }
    if (hasLineBreakOrNul(version)) { setError(error, i18n::text("packio.archive.export.versionLineBreakRejected")); return false; }
    if (hasLineBreakOrNul(minecraft)) { setError(error, i18n::text("packio.archive.export.minecraftLineBreakRejected")); return false; }
    if (hasLineBreakOrNul(loader)) { setError(error, i18n::text("packio.archive.export.loaderLineBreakRejected")); return false; }
    if (hasLineBreakOrNul(loaderVersion)) { setError(error, i18n::text("packio.archive.export.loaderVersionLineBreakRejected")); return false; }
    if (hasNul(manifest.description)) { setError(error, i18n::text("packio.archive.export.descriptionInvalidChars")); return false; }

    // ---- 组件计划：校验声明；随包补丁只能来自实例 .launcher/components 并按 SHA256 授权 ----
    QString normalizedPlan;
    QString planError;
    if (!normalizeComponentPlan(manifest.componentPlan, minecraft, &normalizedPlan, &planError)) {
        setError(error, i18n::text("packio.archive.export.componentPlanInvalid").arg(planError));
        return false;
    }
    QList<QPair<QString, QString>> bundledPatches; // 小写 SHA256、纯文件名
    QString replacementHash; // 组件声明里的替换 JAR SHA256；同内容文件不能借 data/ 或补丁随包
    if (!normalizedPlan.isEmpty()) {
        const QJsonObject planObject = QJsonDocument::fromJson(normalizedPlan.toUtf8()).object();
        replacementHash = planObject.value(QStringLiteral("replacement")).toObject()
                              .value(QStringLiteral("hash")).toString();
        const QJsonArray patches = planObject.value(QStringLiteral("patches")).toArray();
        for (const QJsonValue &value : patches) {
            const QJsonObject patch = value.toObject();
            if (patch.value(QStringLiteral("bundled")).toBool(false))
                bundledPatches.append(qMakePair(patch.value(QStringLiteral("hash")).toString(),
                                                patch.value(QStringLiteral("name")).toString()));
        }
    }

    // ---- 远程模组：只接受带明确来源 ID 的记录；没有记录时 mods.txt 仍写出零字节 ----
    QSet<QString> remotePaths;
    QSet<QString> blockedPaths; // 替换 JAR、OptiFine 等组件专用文件不能随包
    QStringList modLines;
    for (const File &file : manifest.files) {
        const QString componentKind = file.componentKind.trimmed();
        if (!componentKind.isEmpty()) {
            if (componentKind != QStringLiteral("patch") && componentKind != QStringLiteral("replacement")
                && componentKind != QStringLiteral("optifine")) {
                setError(error, i18n::text("packio.archive.export.unknownComponentType").arg(file.componentKind));
                return false;
            }
            if (componentKind != QStringLiteral("patch") && !file.path.isEmpty()) {
                if (!safePath(file.path) || file.path.startsWith(QStringLiteral(".lqj-patches/"))) {
                    setError(error, i18n::text("packio.archive.export.componentFilePathUnsafe").arg(file.path));
                    return false;
                }
                blockedPaths.insert(archiveKey(file.path));
            }
            continue; // 组件专用记录不写入 mods.txt
        }
        const QString platform = file.platform.trimmed().toLower();
        const bool supported = platform == QStringLiteral("modrinth")
            || platform == QStringLiteral("curseforge") || platform == QStringLiteral("ftb");
        const QString label = file.path.isEmpty() ? file.title : file.path;
        if (!supported || file.projectId.trimmed().isEmpty() || file.versionId.trimmed().isEmpty()) {
            setError(error, i18n::text("packio.archive.export.remoteModSourceIdRequired").arg(label));
            return false;
        }
        if (!file.path.startsWith(QStringLiteral("mods/")) || !safePath(file.path)) {
            setError(error, i18n::text("packio.archive.export.remoteModPathInvalid").arg(label));
            return false;
        }
        const QString key = archiveKey(file.path);
        if (remotePaths.contains(key)) {
            setError(error, i18n::text("packio.archive.export.remoteModPathDuplicate").arg(file.path));
            return false;
        }
        remotePaths.insert(key);
        File normalized = file;
        normalized.platform = platform;
        normalized.projectId = file.projectId.trimmed();
        normalized.versionId = file.versionId.trimmed();
        const QString line = modLine(normalized);
        if (line.isEmpty() || hasLineBreakOrNul(line)) {
            setError(error, i18n::text("packio.archive.export.remoteModRecordFailed").arg(label));
            return false;
        }
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(line.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            setError(error, i18n::text("packio.archive.export.remoteModRecordFailed").arg(label));
            return false;
        }
        modLines.append(line);
    }

    // ---- 实例根目录与输出位置 ----
    const QFileInfo rootInfo(instanceRoot);
    if (instanceRoot.isEmpty() || !rootInfo.isDir()) {
        setError(error, i18n::text("packio.archive.export.instanceNotFound"));
        return false;
    }
    const QString rootAbs = QDir::cleanPath(rootInfo.absoluteFilePath());
    const QString rootCanonical = rootInfo.canonicalFilePath();
    if (rootCanonical.isEmpty() || QDir(rootAbs).isRoot()) {
        setError(error, i18n::text("packio.archive.export.instanceUnavailable"));
        return false;
    }
    const QFileInfo outputInfo(output);
    if (outputInfo.isSymLink()) {
        setError(error, i18n::text("packio.archive.export.outputSymlinkRejected").arg(output));
        return false;
    }
    if (outputInfo.exists() && !outputInfo.isFile()) {
        setError(error, i18n::text("packio.archive.export.outputNotRegularFile").arg(output));
        return false;
    }
    const QFileInfo outputParent(outputInfo.absolutePath());
    if (!outputParent.isDir()) {
        setError(error, i18n::text("packio.archive.export.outputDirectoryMissing").arg(outputParent.absoluteFilePath()));
        return false;
    }
    const QString outputAbs = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString outputCanonical = outputInfo.exists() ? outputInfo.canonicalFilePath() : QString();

    // ---- 校验勾选路径：安全、不重复、不重叠，且不直接选中启动器敏感内容 ----
    // 大量单文件勾选时不做两两比较（O(n²)）：记录已出现路径及其全部祖先前缀，按路径层级判断
    // 重复、当前是先前路径的祖先（seenAncestors 命中）或当前落在先前路径之内（祖先在 seenKeys）。
    // 每条路径只检查自己的层级（最多 128 层），提示仍是输入顺序里靠后的那条路径。
    QSet<QString> seenKeys;
    QSet<QString> seenAncestors;
    for (const QString &raw : paths) {
        if (!safePath(raw)) {
            setError(error, i18n::text("packio.archive.export.pathUnsafe").arg(raw));
            return false;
        }
        const QString key = archiveKey(raw);
        bool overlap = seenKeys.contains(key) || seenAncestors.contains(key);
        for (int slash = key.indexOf(QLatin1Char('/')); !overlap && slash >= 0;
             slash = key.indexOf(QLatin1Char('/'), slash + 1)) {
            if (seenKeys.contains(key.left(slash))) overlap = true;
        }
        if (overlap) {
            setError(error, i18n::text("packio.archive.export.pathDuplicateOrOverlap").arg(raw));
            return false;
        }
        // 显式选中的路径不能是启动器内部、账号、凭据、日志、原版核心、OptiFine 或保留区；
        // 勾选普通目录时，内部这些名称由 walk() 跳过。
        if (!exportablePathFor(raw, minecraft)) {
            setError(error, i18n::text("packio.archive.export.forbiddenContent").arg(raw));
            return false;
        }
        if (blockedPaths.contains(key)) {
            setError(error, i18n::text("packio.archive.export.blockedComponent").arg(raw));
            return false;
        }
        seenKeys.insert(key);
        for (int slash = key.indexOf(QLatin1Char('/')); slash >= 0;
             slash = key.indexOf(QLatin1Char('/'), slash + 1)) {
            seenAncestors.insert(key.left(slash));
        }
    }

    // ---- 收集要写入的内容（先全部校验，再开始写临时文件） ----
    ExportCollector collector;
    collector.root = rootAbs;
    collector.rootCanonical = rootCanonical;
    collector.outputAbs = outputAbs;
    collector.outputCanonical = outputCanonical;
    collector.remotePaths = remotePaths;
    collector.blockedPaths = blockedPaths;
    collector.minecraft = minecraft;
    collector.replacementHash = replacementHash;
    // 精确快照模式：只允许 snapshotDirs 中的路径写成空目录项；其余路径必须仍是普通文件。
    collector.exactSnapshot = ctx.exactSnapshot;
    if (ctx.exactSnapshot) {
        for (const QString &dir : ctx.snapshotDirs) {
            if (!safePath(dir)) {
                setError(error, i18n::text("packio.archive.export.pathUnsafe").arg(dir));
                return false;
            }
            collector.exactEmptyDirs.insert(archiveKey(dir));
        }
    }
    for (const QString &raw : paths) {
        if (ctx.cancelled()) { setError(error, i18n::text("packio.archive.cancelled")); return false; }
        if (!collector.take(raw)) {
            setError(error, collector.error.isEmpty() ? i18n::text("packio.archive.export.collectFailed").arg(raw)
                                                      : collector.error);
            return false;
        }
    }

    // ---- 随包补丁：只接受实例 .launcher/components 下按 SHA256 授权的本地文件 ----
    if (!bundledPatches.isEmpty()) {
        const QFileInfo launcherInfo(rootAbs + QStringLiteral("/.launcher"));
        const QFileInfo componentsInfo(rootAbs + QStringLiteral("/.launcher/components"));
        if (launcherInfo.isSymLink() || !launcherInfo.isDir()
            || componentsInfo.isSymLink() || !componentsInfo.isDir()) {
            setError(error, i18n::text("packio.archive.export.componentsDirectoryMissing"));
            return false;
        }
        const QString componentsCanonical = componentsInfo.canonicalFilePath();
        const QString expectedComponents = rootCanonical + QStringLiteral("/.launcher/components");
        if (componentsCanonical.isEmpty() || !samePath(componentsCanonical, expectedComponents)) {
            setError(error, i18n::text("packio.archive.export.componentsDirectoryUntrusted"));
            return false;
        }
        // 键统一按小写 SHA256 查找；未被组件声明引用的条目一律忽略。
        QMap<QString, QString> authorized;
        for (auto it = patchFiles.cbegin(); it != patchFiles.cend(); ++it) {
            const QString key = it.key().trimmed().toLower();
            if (key.isEmpty() || authorized.contains(key)) continue;
            authorized.insert(key, it.value());
        }
        for (const auto &patch : std::as_const(bundledPatches)) {
            const QString &hash = patch.first;
            const QString &patchName = patch.second;
            const QString given = authorized.value(hash);
            if (given.isEmpty()) {
                setError(error, i18n::text("packio.archive.export.bundledPatchMissing").arg(patchName));
                return false;
            }
            if (!QDir::isAbsolutePath(given)) {
                setError(error, i18n::text("packio.archive.export.bundledPatchPathNotAuthorized").arg(patchName));
                return false;
            }
            const QFileInfo patchInfo(given);
            if (patchInfo.isSymLink() || !patchInfo.isFile()) {
                setError(error, i18n::text("packio.archive.export.bundledPatchNotReadable").arg(patchName));
                return false;
            }
            const QString sourceLower = patchInfo.fileName().toLower();
            if (isForbiddenPatchSourceName(sourceLower) || !sourceLower.endsWith(QStringLiteral(".jar"))) {
                setError(error, i18n::text("packio.archive.export.bundledPatchForbidden").arg(patchName));
                return false;
            }
            const QString canonical = patchInfo.canonicalFilePath();
            if (canonical.isEmpty() || !canonical.startsWith(componentsCanonical + QLatin1Char('/'))) {
                setError(error, i18n::text("packio.archive.export.bundledPatchOutsideComponents").arg(patchName));
                return false;
            }
            if (patchInfo.size() <= 0 || patchInfo.size() > kMaxPatchBytes) {
                setError(error, i18n::text("packio.archive.export.bundledPatchSizeInvalid").arg(patchName));
                return false;
            }
            QString actualHash;
            {
                QFile patchFile(canonical);
                QCryptographicHash hashOf(QCryptographicHash::Sha256);
                if (!patchFile.open(QIODevice::ReadOnly) || !hashOf.addData(&patchFile)) {
                    setError(error, i18n::text("packio.archive.export.bundledPatchReadFailed").arg(patchName));
                    return false;
                }
                actualHash = QString::fromLatin1(hashOf.result().toHex());
            }
            if (actualHash != hash) {
                setError(error, i18n::text("packio.archive.export.bundledPatchHashMismatch").arg(patchName));
                return false;
            }
            const QString relativeKey = QStringLiteral(".lqj-patches/") + hash + QStringLiteral(".jar");
            const QString archivePath = QStringLiteral("data/") + relativeKey;
            const QString key = archiveKey(relativeKey);
            if (collector.dataKeys.contains(key)) {
                setError(error, i18n::text("packio.archive.export.duplicatePath").arg(archivePath));
                return false;
            }
            collector.dataKeys.insert(key);
            ExportEntry entry;
            entry.kind = ExportKind::File;
            entry.archivePath = archivePath;
            entry.sourcePath = canonical;
            entry.size = patchInfo.size();
            entry.mode = 0644;
            const QDateTime modified = patchInfo.lastModified();
            if (modified.isValid()) {
                entry.mtimeSecs = modified.toSecsSinceEpoch();
                entry.mtimeNsec = modified.time().msec() * 1000000;
            }
            collector.entries.append(entry);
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
        if (!normalizedPlan.isEmpty())
            text += QStringLiteral("components=") + normalizedPlan + QLatin1Char('\n');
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
    if (!bundledPatches.isEmpty()) {
        ExportEntry entry;
        entry.kind = ExportKind::Directory;
        entry.archivePath = QStringLiteral("data/.lqj-patches");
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
        setError(error, i18n::text("packio.archive.compress.openOutputFailed").arg(output, outputFile.errorString()));
        return false;
    }
    Utf8LocaleGuard locale;
    archive *writer = archive_write_new();
    if (!writer) {
        outputFile.cancelWriting();
        setError(error, i18n::text("packio.archive.compress.writerInitFailed"));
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
        return failWrite(i18n::text("packio.archive.compress.configure7zFailed").arg(archiveError(writer)));
    if (archive_write_set_options(writer, "compression=lzma2") != ARCHIVE_OK
        || archive_write_set_options(writer, "compression-level=9") != ARCHIVE_OK)
        return failWrite(i18n::text("packio.archive.compress.configureLzma2Failed").arg(archiveError(writer)));
    if (archive_write_open2(writer, &outputFile, saveOpen, saveWrite, saveClose, nullptr) != ARCHIVE_OK)
        return failWrite(i18n::text("packio.archive.compress.openOutputWithDetailFailed").arg(archiveError(writer)));

    qint64 done = 0;
    auto report = [&](const QString &path) {
        if (ctx.progress) ctx.progress(i18n::text("packio.archive.compress.progress").arg(path), done, total);
    };
    for (const ExportEntry &item : std::as_const(items)) {
        if (ctx.cancelled()) return failWrite(i18n::text("packio.archive.cancelled"));
        if (item.kind != ExportKind::Directory) report(item.archivePath);
        archive_entry *entry = archive_entry_new();
        if (!entry) return failWrite(i18n::text("packio.archive.compress.outOfMemory"));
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
            return failWrite(i18n::text("packio.archive.writeFailed").arg(item.archivePath, detail));
        }
        if (item.kind == ExportKind::Meta) {
            if (item.size > 0) {
                const la_ssize_t put = archive_write_data(writer, item.content.constData(), size_t(item.size));
                if (put != item.size) {
                    const QString detail = archiveError(writer);
                    archive_entry_free(entry);
                    return failWrite(i18n::text("packio.archive.writeFailed").arg(item.archivePath, detail));
                }
                done += item.size;
                report(item.archivePath);
            }
        } else if (item.kind == ExportKind::File) {
            QFile input(item.sourcePath);
            if (!input.open(QIODevice::ReadOnly)) {
                const QString detail = input.errorString();
                archive_entry_free(entry);
                return failWrite(i18n::text("packio.archive.compress.readInputFailed").arg(item.archivePath, detail));
            }
            const qint64 expected = item.size;
            qint64 fed = 0;
            bool dataOk = true;
            QString detail;
            while (true) {
                if (ctx.cancelled()) {
                    archive_entry_free(entry);
                    return failWrite(i18n::text("packio.archive.cancelled"));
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
                    detail = i18n::text("packio.archive.compress.fileGrew");
                    break;
                }
            }
            const bool readFailed = input.error() != QFileDevice::NoError;
            const QString readDetail = input.errorString();
            if (!dataOk || readFailed || fed != expected) {
                archive_entry_free(entry);
                return failWrite(i18n::text("packio.archive.compress.readIncomplete")
                                     .arg(item.archivePath, dataOk ? readDetail : detail));
            }
        }
        archive_entry_free(entry);
    }
    if (ctx.progress) ctx.progress(i18n::text("packio.archive.compress.finishing"), total, total);
    const int closeResult = archive_write_close(writer);
    const QString closeDetail = closeResult == ARCHIVE_OK ? QString() : archiveError(writer);
    archive_write_free(writer);
    writer = nullptr;
    if (closeResult != ARCHIVE_OK) {
        outputFile.cancelWriting();
        setError(error, i18n::text("packio.archive.compress.finishFailed").arg(closeDetail));
        return false;
    }
    if (!outputFile.commit()) {
        setError(error, i18n::text("packio.archive.compress.saveFailed").arg(output, outputFile.errorString()));
        return false;
    }
    setError(error, QString());
    return true;
}

} // namespace packs
