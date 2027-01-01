#include "packtypes.h"
#include "packarchive.h"
#include "i18n.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <functional>

// 整合包格式识别与清单解析。所有路径内部一律使用正斜杠，路径相对关系：
//   File.source -> 传给 parse() 的 root（即解包后的源目录，可含一层包装文件夹）
//   File.path   -> 导入后的游戏实例根目录
// 清单内的路径先按安全规则校验，绝不接受穿越、绝对路径、链接或不安全字符。

namespace {

using namespace packs;

constexpr qint64 kMaxManifestBytes = 16LL * 1024 * 1024;
constexpr qint64 kMaxItemBytes = 1LL * 1024 * 1024 * 1024;
constexpr qint64 kMaxModsTextBytes = 8LL * 1024 * 1024;
constexpr qint64 kMaxMetaTextBytes = 1LL * 1024 * 1024;
constexpr qint64 kMaxModLineBytes = 256LL * 1024;
constexpr int kMaxFiles = 100000;

void setError(QString *error, const QString &message)
{
    if (error) *error = message;
}

bool hasNul(const QString &value)
{
    return value.contains(QChar(0));
}

// allowLayout 为真时允许换行、回车与制表符（描述文本）。
bool hasControl(const QString &value, bool allowLayout = false)
{
    for (const QChar ch : value) {
        const ushort u = ch.unicode();
        if (u == 0) return true;
        if (allowLayout && (u == '\n' || u == '\r' || u == '\t')) continue;
        if (u < 0x20 || u == 0x7f) return true;
    }
    return false;
}

bool validHex(const QString &value, int length)
{
    if (value.size() != length) return false;
    for (const QChar ch : value) {
        const ushort u = ch.unicode();
        const bool digit = u >= '0' && u <= '9';
        const bool lower = u >= 'a' && u <= 'f';
        const bool upper = u >= 'A' && u <= 'F';
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

bool validLoaderToken(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9_+.~-]{1,160}$"));
    return !value.contains(QStringLiteral("..")) && pattern.match(value).hasMatch();
}

QString normKey(const QString &path)
{
    return path.normalized(QString::NormalizationForm_C).toCaseFolded();
}

// 与 packworkflow 的 usableTarget 保持一致：路径安全，且不落在启动器保留位置。
bool usableTarget(const QString &path)
{
    if (!safePath(path)) return false;
    const QString first = path.section(QLatin1Char('/'), 0, 0).toLower();
    return first != QStringLiteral(".launcher") && first != QStringLiteral("accounts.json")
        && first != QStringLiteral("launcher_accounts.json") && first != QStringLiteral("libraries")
        && first != QStringLiteral("versions") && first != QStringLiteral("assets");
}

QString joinRel(const QString &left, const QString &right)
{
    if (left.isEmpty()) return right;
    if (right.isEmpty()) return left;
    return left + QLatin1Char('/') + right;
}

QString fileStem(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? path : path.mid(slash + 1);
}

QString cleanIcon(const QString &raw)
{
    const QString text = raw.trimmed();
    if (hasControl(text)) return QString();
    return text;
}

bool textField(const QString &raw, const QString &label, QString *out, QString *error)
{
    const QString text = raw.trimmed();
    if (hasControl(text)) {
        setError(error, i18n::text("packmeta.common.invalid_chars").arg(label));
        return false;
    }
    *out = text;
    return true;
}

bool descriptionField(const QString &raw, const QString &label, QString *out, QString *error)
{
    if (hasControl(raw, true)) {
        setError(error, i18n::text("packmeta.common.invalid_chars").arg(label));
        return false;
    }
    *out = raw;
    return true;
}

bool validHttpsUrl(const QString &raw)
{
    const QString text = raw.trimmed();
    if (text.isEmpty() || text.size() > 4096 || hasControl(text)) return false;
    // FTB 官方清单的部分 URL 含未编码空格（如 "FTB Academy-1.1.0"）；空格按 %20 校验，原样保留给下载层编码。
    QString checked = text;
    if (checked.contains(QLatin1Char(' '))) checked.replace(QLatin1Char(' '), QStringLiteral("%20"));
    const QUrl url(checked, QUrl::StrictMode);
    if (!url.isValid() || url.scheme() != QStringLiteral("https") || url.host().isEmpty()) return false;
    if (!url.userInfo().isEmpty()) return false;
    const int port = url.port();
    if (port == 0 || port > 65535) return false;
    return true;
}

struct SourceDir {
    QString rootAbs;
    QString baseRel;
    QString baseAbs;
    QString basePrefix;
    QString fallbackName;

    QString rel(const QString &sub) const
    {
        return basePrefix.isEmpty() ? sub : basePrefix + sub;
    }
    QString abs(const QString &sub) const
    {
        return sub.isEmpty() ? baseAbs : baseAbs + QLatin1Char('/') + sub;
    }
};

bool readTextFile(const QString &abs, qint64 maxBytes, const QString &label, QByteArray *out, QString *error)
{
    const QFileInfo info(abs);
    if (info.isSymLink()) {
        setError(error, i18n::text("packmeta.common.not_symlink").arg(label));
        return false;
    }
    if (!info.exists() || !info.isFile()) {
        setError(error, i18n::text("packmeta.common.not_found").arg(label));
        return false;
    }
    if (info.size() > maxBytes) {
        setError(error, i18n::text("packmeta.common.too_large").arg(label));
        return false;
    }
    QFile file(abs);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(error, i18n::text("packmeta.common.cannot_read").arg(label));
        return false;
    }
    *out = file.readAll();
    if (out->size() > maxBytes) {
        setError(error, i18n::text("packmeta.common.too_large").arg(label));
        return false;
    }
    if (out->startsWith(QByteArrayLiteral("\xEF\xBB\xBF"))) out->remove(0, 3);
    return true;
}

bool loadJsonObject(const QString &abs, const QString &label, QJsonObject *out, QString *error)
{
    QByteArray raw;
    if (!readTextFile(abs, kMaxManifestBytes, label, &raw, error)) return false;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        setError(error, i18n::text("packmeta.common.not_json_object").arg(label));
        return false;
    }
    *out = document.object();
    return true;
}

// 探测 base 下的一个相对路径。链接或非普通文件视为明确错误。
// 探测 base 下的一个相对路径；逐段检查链接，避免通过中间目录链接越界（如 .ftbapp）。
bool probeBase(const SourceDir &c, const QString &rel, bool *present, QString *error)
{
    *present = false;
    const QStringList parts = rel.split(QLatin1Char('/'));
    QString built;
    for (int i = 0; i < parts.size(); ++i) {
        built = built.isEmpty() ? parts.at(i) : built + QLatin1Char('/') + parts.at(i);
        const QFileInfo info(c.abs(built));
        const bool last = i + 1 == parts.size();
        if (info.isSymLink()) {
            setError(error, i18n::text("packmeta.common.not_symlink").arg(c.rel(rel)));
            return false;
        }
        if (!last) {
            if (!info.exists() || !info.isDir()) return true; // 中间层缺失或不是目录：候选文件不存在
            continue;
        }
        *present = info.exists();
        if (info.exists() && !info.isFile()) {
            setError(error, i18n::text("packmeta.common.not_regular_file").arg(c.rel(rel)));
            return false;
        }
    }
    return true;
}

bool probeDir(const SourceDir &c, const QString &rel, bool *present, QString *error)
{
    const QFileInfo info(c.abs(rel));
    const QString label = c.rel(rel);
    if (info.isSymLink()) {
        setError(error, i18n::text("packmeta.common.not_symlink").arg(label));
        return false;
    }
    *present = info.exists();
    if (info.exists() && !info.isDir()) {
        setError(error, i18n::text("packmeta.common.not_directory").arg(label));
        return false;
    }
    return true;
}

// 读取 base 下可选 JSON 清单；present 返回是否存在。存在但不是合法对象时失败。
bool readOptionalJson(const SourceDir &c, const QString &rel, QJsonObject *out, bool *present,
                      QString *error, bool *invalid)
{
    *present = false;
    if (invalid) *invalid = false;
    bool exists = false;
    if (!probeBase(c, rel, &exists, error)) { if (invalid) *invalid = true; return false; }
    if (!exists) return true;
    if (!loadJsonObject(c.abs(rel), c.rel(rel), out, error)) { if (invalid) *invalid = true; return false; }
    *present = true;
    return true;
}

// ---------------- 本地文件扫描 ----------------

struct LocalEntry {
    QString target;
    QString source;
};

bool scanDirTree(const SourceDir &c, const QString &dirRel, const QString &skipTopRel,
                 QList<LocalEntry> *out, QString *error, const QString &targetPrefix = QString())
{
    bool present = false;
    if (!probeDir(c, dirRel, &present, error)) return false;
    if (!present) return true;

    const QString prefix = c.basePrefix + dirRel + QLatin1Char('/');
    std::function<bool(const QString &, const QString &)> walk = [&](const QString &absDir, const QString &relDir) -> bool {
        const QFileInfoList entries = QDir(absDir).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
            QDir::Name | QDir::DirsFirst);
        for (const QFileInfo &entry : entries) {
            const QString name = entry.fileName();
            const QString rel = joinRel(relDir, name);
            if (name == QStringLiteral("__MACOSX")) continue;
            if (name == QStringLiteral(".git")) continue;
            if (entry.isSymLink()) {
                setError(error, i18n::text("packmeta.files.unsupported_link").arg(prefix + rel));
                return false;
            }
            if (entry.isDir()) {
                if (!walk(entry.absoluteFilePath(), rel)) return false;
                continue;
            }
            if (!entry.isFile()) {
                setError(error, i18n::text("packmeta.files.unsupported_type").arg(prefix + rel));
                return false;
            }
            if (name == QStringLiteral(".DS_Store") || name == QStringLiteral("Thumbs.db")
                || name == QStringLiteral("desktop.ini") || name.startsWith(QStringLiteral("._")))
                continue;
            if (!skipTopRel.isEmpty() && rel == skipTopRel) continue;
            if (!safePath(rel)) {
                setError(error, i18n::text("packmeta.files.unsafe_path").arg(prefix + rel));
                return false;
            }
            if (!usableTarget(rel)) {
                setError(error, i18n::text("packmeta.files.reserved_path").arg(prefix + rel));
                return false;
            }
            LocalEntry item;
            item.target = targetPrefix.isEmpty() ? rel : joinRel(targetPrefix, rel);
            item.source = prefix + rel;
            if (!safePath(item.source)) {
                setError(error, i18n::text("packmeta.files.unsafe_path").arg(prefix + rel));
                return false;
            }
            out->append(item);
            if (out->size() > kMaxFiles) {
                setError(error, i18n::text("packmeta.files.too_many"));
                return false;
            }
        }
        return true;
    };
    return walk(c.abs(dirRel), QString());
}

// 扫描一个覆盖目录并并入 localMap。overwrite 为真时高优先级目录覆盖低优先级目录。
bool collectOverrideDir(const SourceDir &c, const QString &dirRel, const QString &skipTopRel,
                        bool overwrite, QMap<QString, File> *localMap, QString *error)
{
    QList<LocalEntry> entries;
    if (!scanDirTree(c, dirRel, skipTopRel, &entries, error)) return false;
    QSet<QString> within;
    for (const LocalEntry &entry : entries) {
        const QString key = normKey(entry.target);
        if (within.contains(key)) {
            setError(error, i18n::text("packmeta.files.duplicate_path").arg(entry.target));
            return false;
        }
        within.insert(key);
        if (!overwrite && localMap->contains(key)) {
            setError(error, i18n::text("packmeta.files.duplicate_path").arg(entry.target));
            return false;
        }
        File file;
        file.path = entry.target;
        file.source = entry.source;
        localMap->insert(key, file);
    }
    return true;
}

// 合并本地与远程条目：path 非空的按路径排序；path 为空的远程条目保留在原顺序并排在后面。
bool finishFiles(Manifest *manifest, const QMap<QString, File> &localMap, const QMap<QString, File> &remoteMap,
                 const QList<File> &emptyRemote, QString *error)
{
    QList<File> files;
    files.reserve(localMap.size() + remoteMap.size() + emptyRemote.size());
    for (auto it = localMap.cbegin(); it != localMap.cend(); ++it) files.append(it.value());
    for (auto it = remoteMap.cbegin(); it != remoteMap.cend(); ++it) files.append(it.value());
    files += emptyRemote;
    if (files.size() > kMaxFiles) {
        setError(error, i18n::text("packmeta.files.too_many"));
        return false;
    }
    std::stable_sort(files.begin(), files.end(), [](const File &a, const File &b) {
        const bool aEmpty = a.path.isEmpty();
        const bool bEmpty = b.path.isEmpty();
        if (aEmpty != bEmpty) return bEmpty;
        if (aEmpty) return false;
        return a.path < b.path;
    });
    manifest->files = files;
    return true;
}

// 追加远程条目；path 为空时保留顺序。重复路径返回错误。
bool appendRemote(const File &file, QMap<QString, File> *remoteMap, QList<File> *emptyRemote, QString *error)
{
    if (file.path.isEmpty()) {
        emptyRemote->append(file);
        return true;
    }
    const QString key = normKey(file.path);
    if (remoteMap->contains(key)) {
        setError(error, i18n::text("packmeta.files.duplicate_path").arg(file.path));
        return false;
    }
    remoteMap->insert(key, file);
    return true;
}

// ---------------- 加载器与版本 ----------------

QString loaderKeyFromName(const QString &raw)
{
    QString value = raw.trimmed().toLower();
    value.remove(QLatin1Char(' ')).remove(QLatin1Char('-')).remove(QLatin1Char('_'));
    if (value == QStringLiteral("none") || value == QStringLiteral("vanilla")) return QStringLiteral("none");
    if (value == QStringLiteral("forge") || value == QStringLiteral("minecraftforge")) return QStringLiteral("forge");
    if (value == QStringLiteral("neoforge") || value == QStringLiteral("neoforged")) return QStringLiteral("neoforge");
    if (value == QStringLiteral("fabric") || value == QStringLiteral("fabricloader")) return QStringLiteral("fabric");
    if (value == QStringLiteral("quilt") || value == QStringLiteral("quiltloader")) return QStringLiteral("quilt");
    if (value == QStringLiteral("liteloader")) return QStringLiteral("liteloader");
    if (value == QStringLiteral("legacyfabric") || value == QStringLiteral("legacyfabricloader")) return QStringLiteral("legacyfabric");
    return QString();
}

QString loaderKeyFromPatchId(const QString &id)
{
    const QString value = id.trimmed().toLower();
    if (value == QStringLiteral("net.minecraftforge") || value == QStringLiteral("forge")
        || value == QStringLiteral("net.minecraftforge.forge") || value == QStringLiteral("net.minecraftforge.fmlloader"))
        return QStringLiteral("forge");
    if (value == QStringLiteral("net.neoforged") || value == QStringLiteral("neoforge")
        || value == QStringLiteral("net.neoforged.neoforge") || value == QStringLiteral("net.neoforged.fancymodloader"))
        return QStringLiteral("neoforge");
    if (value == QStringLiteral("net.fabricmc.fabric-loader") || value == QStringLiteral("fabric")
        || value == QStringLiteral("fabric-loader"))
        return QStringLiteral("fabric");
    if (value == QStringLiteral("org.quiltmc.quilt-loader") || value == QStringLiteral("quilt")
        || value == QStringLiteral("quilt-loader"))
        return QStringLiteral("quilt");
    if (value == QStringLiteral("com.mumfrey.liteloader") || value == QStringLiteral("liteloader"))
        return QStringLiteral("liteloader");
    if (value == QStringLiteral("net.legacyfabric.legacy-fabric-loader") || value == QStringLiteral("legacyfabric")
        || value == QStringLiteral("legacy-fabric-loader"))
        return QStringLiteral("legacyfabric");
    return QString();
}

bool normalizeLoaderVersion(const QString &loader, const QString &minecraft, const QString &raw, QString *out)
{
    QString value = raw.trimmed();
    auto strip = [&](const QString &prefix) {
        if (!prefix.isEmpty() && value.startsWith(prefix, Qt::CaseInsensitive)) value = value.mid(prefix.size());
    };
    auto stripMc = [&]() {
        if (!minecraft.isEmpty() && value.startsWith(minecraft + QLatin1Char('-'), Qt::CaseInsensitive))
            value = value.mid(minecraft.size() + 1);
    };
    if (loader == QStringLiteral("forge")) {
        strip(QStringLiteral("forge-"));
        stripMc();
    } else if (loader == QStringLiteral("neoforge")) {
        strip(QStringLiteral("neoforge-"));
        if (!minecraft.isEmpty() && value.startsWith(minecraft + QStringLiteral("-forge-"), Qt::CaseInsensitive))
            value = value.mid(minecraft.size() + 7);
        else
            stripMc();
    } else if (loader == QStringLiteral("fabric")) {
        strip(QStringLiteral("fabric-loader-"));
        strip(QStringLiteral("fabric-"));
    } else if (loader == QStringLiteral("quilt")) {
        strip(QStringLiteral("quilt-loader-"));
        strip(QStringLiteral("quilt-"));
    } else if (loader == QStringLiteral("liteloader")) {
        strip(QStringLiteral("liteloader-"));
    } else if (loader == QStringLiteral("legacyfabric")) {
        strip(QStringLiteral("legacy-fabric-loader-"));
        strip(QStringLiteral("legacyfabric-"));
    }
    *out = value;
    return true;
}

bool setMinecraftField(Manifest *manifest, const QString &raw, const QString &label, QString *error)
{
    const QString value = raw.trimmed();
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_.+-]{0,63}$"));
    if (value.isEmpty() || !pattern.match(value).hasMatch()) {
        setError(error, value.isEmpty() ? i18n::text("packmeta.field.missing_game_version").arg(label)
                                        : i18n::text("packmeta.field.invalid_game_version").arg(label, value));
        return false;
    }
    manifest->minecraft = value;
    return true;
}

// 设定加载器与锁定版本。key 为空表示不支持/未识别；none 时不接受版本号。
bool setLoaderField(Manifest *manifest, const QString &key, const QString &rawVersion, const QString &label,
                    QString *error)
{
    if (key.isEmpty()) {
        setError(error, i18n::text("packmeta.field.unsupported_loader").arg(label));
        return false;
    }
    const QString raw = rawVersion.trimmed();
    if (key == QStringLiteral("none")) {
        if (!raw.isEmpty()) {
            setError(error, i18n::text("packmeta.field.vanilla_loader_version").arg(label));
            return false;
        }
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
        return true;
    }
    QString version;
    normalizeLoaderVersion(key, manifest->minecraft, raw, &version);
    if (version.isEmpty()) {
        setError(error, i18n::text("packmeta.field.loader_version_unlocked").arg(label));
        return false;
    }
    if (!validLoaderToken(version)) {
        setError(error, i18n::text("packmeta.field.invalid_loader_version").arg(label, raw));
        return false;
    }
    manifest->loader = key;
    manifest->loaderVersion = version;
    return true;
}

QString loaderDisplayName(const QString &key)
{
    if (key == QStringLiteral("fabric")) return QStringLiteral("Fabric");
    if (key == QStringLiteral("quilt")) return QStringLiteral("Quilt");
    if (key == QStringLiteral("forge")) return QStringLiteral("Forge");
    if (key == QStringLiteral("neoforge")) return QStringLiteral("NeoForge");
    if (key == QStringLiteral("liteloader")) return QStringLiteral("LiteLoader");
    if (key == QStringLiteral("legacyfabric")) return QStringLiteral("Legacy Fabric");
    return key;
}

// ---------------- LQJ ----------------

QString unescapeLqjDescription(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        const QChar ch = raw.at(i);
        if (ch != QLatin1Char('\\') || i + 1 >= raw.size()) {
            out += ch;
            continue;
        }
        const QChar next = raw.at(i + 1);
        if (next == QLatin1Char('n')) {
            out += QLatin1Char('\n');
            ++i;
        } else if (next == QLatin1Char('\\')) {
            out += QLatin1Char('\\');
            ++i;
        } else {
            out += ch;
        }
    }
    return out;
}

bool parseLqjFields(const QByteArray &bytes, const QString &fileName,
                    QList<QPair<QString, QString>> *fields, QString *error)
{
    const QString text = QString::fromUtf8(bytes);
    if (hasNul(text)) {
        setError(error, i18n::text("packmeta.common.invalid_chars").arg(fileName));
        return false;
    }
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i);
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            setError(error, i18n::text("packmeta.kv.malformed_line").arg(fileName).arg(i + 1));
            return false;
        }
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1);
        if (key.isEmpty() || hasControl(key)) {
            setError(error, i18n::text("packmeta.kv.invalid_field_name").arg(fileName).arg(i + 1));
            return false;
        }
        for (const auto &field : std::as_const(*fields)) {
            if (field.first == key) {
                setError(error, i18n::text("packmeta.kv.duplicate_field").arg(fileName, key));
                return false;
            }
        }
        fields->append({key, value});
    }
    return true;
}

QString lqjField(const QList<QPair<QString, QString>> &fields, const QString &name, bool *found = nullptr)
{
    for (const auto &field : fields) {
        if (field.first == name) {
            if (found) *found = true;
            return field.second;
        }
    }
    if (found) *found = false;
    return QString();
}

void warnUnknownFields(const QList<QPair<QString, QString>> &fields, const QStringList &allowed,
                       const QString &fileName, QStringList *warnings)
{
    for (const auto &field : fields) {
        if (!allowed.contains(field.first))
            warnings->append(i18n::text("packmeta.kv.unknown_field_ignored").arg(fileName, field.first));
    }
}

bool parseLqj(const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("LQJ");

    // game.txt
    bool exists = false;
    if (!probeBase(c, QStringLiteral("game.txt"), &exists, error) || !exists) {
        if (exists) return false;
        setError(error, i18n::text("packmeta.lqj.missing_game"));
        return false;
    }
    QByteArray raw;
    if (!readTextFile(c.abs(QStringLiteral("game.txt")), kMaxMetaTextBytes, QStringLiteral("game.txt"), &raw, error))
        return false;
    QList<QPair<QString, QString>> fields;
    if (!parseLqjFields(raw, QStringLiteral("game.txt"), &fields, error)) return false;
    warnUnknownFields(fields, {QStringLiteral("minecraft"), QStringLiteral("loader"), QStringLiteral("loaderVersion"),
                               QStringLiteral("components")},
                      QStringLiteral("game.txt"), &manifest->warnings);
    bool found = false;
    const QString minecraft = lqjField(fields, QStringLiteral("minecraft"), &found);
    if (!found || minecraft.trimmed().isEmpty()) {
        setError(error, i18n::text("packmeta.lqj.missing_minecraft_field"));
        return false;
    }
    if (!setMinecraftField(manifest, minecraft, QStringLiteral("game.txt"), error)) return false;
    const QString loaderRaw = lqjField(fields, QStringLiteral("loader")).trimmed();
    const QString loaderVersionRaw = lqjField(fields, QStringLiteral("loaderVersion")).trimmed();
    if (loaderRaw.isEmpty() || loaderRaw.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0
        || loaderRaw.compare(QStringLiteral("vanilla"), Qt::CaseInsensitive) == 0) {
        if (!loaderVersionRaw.isEmpty()) {
            setError(error, i18n::text("packmeta.lqj.vanilla_loader_version"));
            return false;
        }
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
    } else {
        const QString key = loaderKeyFromName(loaderRaw);
        if (key.isEmpty() || key == QStringLiteral("none")) {
            setError(error, i18n::text("packmeta.lqj.unsupported_loader").arg(loaderRaw));
            return false;
        }
        if (!setLoaderField(manifest, key, loaderVersionRaw, QStringLiteral("game.txt"), error)) return false;
    }

    // components：组件计划（可选）。旧包没有这一行；存在时必须是紧凑单行 JSON 对象。
    bool hasComponents = false;
    const QString componentsRaw = lqjField(fields, QStringLiteral("components"), &hasComponents);
    if (hasComponents && !componentsRaw.trimmed().isEmpty()) {
        QString normalized;
        QString planError;
        if (!normalizeComponentPlan(componentsRaw, manifest->minecraft, &normalized, &planError)) {
            setError(error, i18n::text("packmeta.lqj.invalid_components").arg(planError));
            return false;
        }
        manifest->componentPlan = normalized;
    }

    // name.txt
    if (!probeBase(c, QStringLiteral("name.txt"), &exists, error) || !exists) {
        if (exists) return false;
        setError(error, i18n::text("packmeta.lqj.missing_name"));
        return false;
    }
    if (!readTextFile(c.abs(QStringLiteral("name.txt")), kMaxMetaTextBytes, QStringLiteral("name.txt"), &raw, error))
        return false;
    fields.clear();
    if (!parseLqjFields(raw, QStringLiteral("name.txt"), &fields, error)) return false;
    warnUnknownFields(fields, {QStringLiteral("name"), QStringLiteral("icon"), QStringLiteral("description")},
                      QStringLiteral("name.txt"), &manifest->warnings);
    const QString nameRaw = lqjField(fields, QStringLiteral("name"), &found);
    if (!found || nameRaw.trimmed().isEmpty()) {
        setError(error, i18n::text("packmeta.lqj.missing_name_field"));
        return false;
    }
    QString name;
    if (!textField(nameRaw, i18n::text("packmeta.label.pack_name"), &name, error)) return false;
    manifest->name = name;
    const QString iconRaw = lqjField(fields, QStringLiteral("icon"), &found);
    const QString icon = cleanIcon(iconRaw);
    manifest->icon = icon;
    const QString descriptionRaw = lqjField(fields, QStringLiteral("description"), &found);
    const QString description = unescapeLqjDescription(descriptionRaw);
    if (!descriptionField(description, i18n::text("packmeta.label.pack_description"), &manifest->description, error)) return false;

    // version.txt
    if (!probeBase(c, QStringLiteral("version.txt"), &exists, error) || !exists) {
        if (exists) return false;
        setError(error, i18n::text("packmeta.lqj.missing_version"));
        return false;
    }
    if (!readTextFile(c.abs(QStringLiteral("version.txt")), kMaxMetaTextBytes, QStringLiteral("version.txt"), &raw, error))
        return false;
    {
        const QString text = QString::fromUtf8(raw);
        if (hasNul(text)) {
            setError(error, i18n::text("packmeta.lqj.version_invalid_chars"));
            return false;
        }
        const QString trimmed = text.trimmed();
        if (trimmed.isEmpty()) {
            setError(error, i18n::text("packmeta.lqj.version_missing"));
            return false;
        }
        if (trimmed.contains(QLatin1Char('\n')) || trimmed.contains(QLatin1Char('\r'))) {
            setError(error, i18n::text("packmeta.lqj.version_multiple_lines"));
            return false;
        }
        if (hasControl(trimmed)) {
            setError(error, i18n::text("packmeta.lqj.version_invalid_chars"));
            return false;
        }
        manifest->version = trimmed;
    }

    // mods.txt
    QMap<QString, File> remoteMap;
    if (!probeBase(c, QStringLiteral("mods.txt"), &exists, error)) return false;
    if (exists) {
        if (!readTextFile(c.abs(QStringLiteral("mods.txt")), kMaxModsTextBytes, QStringLiteral("mods.txt"), &raw, error))
            return false;
        const QString text = QString::fromUtf8(raw);
        if (hasNul(text)) {
            setError(error, i18n::text("packmeta.lqj.mods_invalid_chars"));
            return false;
        }
        const QStringList lines = text.split(QLatin1Char('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            QString line = lines.at(i);
            if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
            if (line.trimmed().isEmpty()) continue;
            File file;
            QString lineError;
            if (!parseModLine(line, &file, &lineError)) {
                setError(error, i18n::text("packmeta.lqj.mods_invalid_line").arg(i + 1).arg(lineError));
                return false;
            }
            file.required = true;
            const QString key = normKey(file.path);
            if (remoteMap.contains(key)) {
                setError(error, i18n::text("packmeta.lqj.mods_duplicate_path").arg(file.path));
                return false;
            }
            remoteMap.insert(key, file);
        }
    }

    // data/
    QMap<QString, File> localMap;
    if (!probeDir(c, QStringLiteral("data"), &exists, error)) return false;
    if (exists && !collectOverrideDir(c, QStringLiteral("data"), QString(), false, &localMap, error)) return false;

    // data/.lqj-patches 是随包补丁的保留区：只允许由 components 声明、且 SHA256 与文件名一致的
    // <hash>.jar；其余 data/ 文件必须符合普通导出过滤（内部、账号、凭据、日志、原版核心、
    // OptiFine 二进制等不可混入；config/optifine、resourcepacks/<包>/optifine 等合法配置与
    // 资源、普通模组可以导入）。保留区内的条目不会作为普通游戏文件导入。
    // 组件声明里已经写明的替换 JAR 不可随包：data/ 中与替换 JAR 内容相同（SHA256 一致、文件名
    // 不同）的文件同样是在分发替换 JAR，拒绝导入。
    QString replacementHash;
    if (!manifest->componentPlan.isEmpty()) {
        const QJsonObject planObject = QJsonDocument::fromJson(manifest->componentPlan.toUtf8()).object();
        replacementHash = planObject.value(QStringLiteral("replacement")).toObject()
                              .value(QStringLiteral("hash")).toString();
    }
    QMap<QString, File> reservedPatches; // 小写 SHA256 -> 随包补丁记录
    for (auto it = localMap.begin(); it != localMap.end();) {
        const QString &dataPath = it.value().path;
        const QString first = dataPath.section(QLatin1Char('/'), 0, 0);
        if (first.compare(QStringLiteral(".lqj-patches"), Qt::CaseInsensitive) == 0) {
            if (first != QStringLiteral(".lqj-patches")) {
                setError(error, i18n::text("packmeta.lqj.reserved_dir_name").arg(dataPath));
                return false;
            }
            it = localMap.erase(it);
            continue;
        }
        if (!exportablePathFor(dataPath, manifest->minecraft)) {
            setError(error, i18n::text("packmeta.lqj.file_forbidden").arg(dataPath));
            return false;
        }
        if (!replacementHash.isEmpty()) {
            QFile candidate(c.abs(QStringLiteral("data/") + dataPath));
            QCryptographicHash hashOf(QCryptographicHash::Sha256);
            if (candidate.open(QIODevice::ReadOnly) && hashOf.addData(&candidate)
                && QString::fromLatin1(hashOf.result().toHex()) == replacementHash) {
                setError(error, i18n::text("packmeta.lqj.replacement_bundled").arg(dataPath));
                return false;
            }
        }
        ++it;
    }
    bool reservedPresent = false;
    if (!probeDir(c, QStringLiteral("data/.lqj-patches"), &reservedPresent, error)) return false;
    if (reservedPresent) {
        const QDir reservedDir(c.abs(QStringLiteral("data/.lqj-patches")));
        const QFileInfoList entries = reservedDir.entryInfoList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &entry : entries) {
            const QString name = entry.fileName();
            if (entry.isSymLink() || !entry.isFile()) {
                setError(error, i18n::text("packmeta.lqj.bundled_patch_only").arg(name));
                return false;
            }
            static const QRegularExpression patchFilePattern(QStringLiteral("^[0-9a-f]{64}\\.jar$"));
            if (!patchFilePattern.match(name).hasMatch()) {
                setError(error, i18n::text("packmeta.lqj.bundled_patch_name").arg(name));
                return false;
            }
            const QString hash = name.left(64);
            const QFileInfo info(entry.absoluteFilePath());
            if (info.size() <= 0 || info.size() > kMaxItemBytes) {
                setError(error, i18n::text("packmeta.lqj.bundled_patch_size").arg(name));
                return false;
            }
            QFile patchFile(entry.absoluteFilePath());
            QCryptographicHash hashOf(QCryptographicHash::Sha256);
            if (!patchFile.open(QIODevice::ReadOnly) || !hashOf.addData(&patchFile)) {
                setError(error, i18n::text("packmeta.lqj.bundled_patch_unreadable").arg(name));
                return false;
            }
            if (QString::fromLatin1(hashOf.result().toHex()) != hash) {
                setError(error, i18n::text("packmeta.lqj.bundled_patch_checksum").arg(name));
                return false;
            }
            File file;
            file.path = QStringLiteral(".lqj-patches/") + name;
            file.source = c.basePrefix + QStringLiteral("data/.lqj-patches/") + name;
            file.sha256 = hash;
            file.size = info.size();
            file.required = true;
            file.componentKind = QStringLiteral("patch");
            reservedPatches.insert(hash, file);
        }
    }

    // 随包补丁的声明与保留区文件必须一一对应：缺文件或缺少声明都拒绝，避免漏装或夹带。
    if (!manifest->componentPlan.isEmpty()) {
        const QJsonObject planObject = QJsonDocument::fromJson(manifest->componentPlan.toUtf8()).object();
        const QJsonArray patches = planObject.value(QStringLiteral("patches")).toArray();
        for (const QJsonValue &value : patches) {
            const QJsonObject patch = value.toObject();
            if (!patch.value(QStringLiteral("bundled")).toBool(false)) continue;
            const QString hash = patch.value(QStringLiteral("hash")).toString();
            const QString name = patch.value(QStringLiteral("name")).toString();
            auto it = reservedPatches.find(hash);
            if (it == reservedPatches.end()) {
                setError(error, i18n::text("packmeta.lqj.bundled_patch_missing").arg(hash, name));
                return false;
            }
            localMap.insert(normKey(it.value().path), it.value());
            reservedPatches.erase(it);
        }
    }
    if (!reservedPatches.isEmpty()) {
        setError(error, i18n::text("packmeta.lqj.bundled_patch_undeclared").arg(reservedPatches.first().path));
        return false;
    }

    // 导出时 data/ 会跳过远程模组路径，以 mods.txt 为准；手制包同时出现时同样以清单为准。
    for (auto it = remoteMap.cbegin(); it != remoteMap.cend(); ++it) {
        if (localMap.contains(it.key())) {
            localMap.remove(it.key());
            manifest->warnings.append(i18n::text("packmeta.lqj.mods_data_overlap").arg(it.value().path));
        }
    }
    QList<File> empty;
    return finishFiles(manifest, localMap, remoteMap, empty, error);
}

// ---------------- MultiMC / Prism ----------------

QString unescapeProperties(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        const QChar ch = raw.at(i);
        if (ch != QLatin1Char('\\') || i + 1 >= raw.size()) {
            out += ch;
            continue;
        }
        const QChar next = raw.at(i + 1);
        if (next == QLatin1Char('n')) { out += QLatin1Char('\n'); ++i; }
        else if (next == QLatin1Char('r')) { out += QLatin1Char('\r'); ++i; }
        else if (next == QLatin1Char('t')) { out += QLatin1Char('\t'); ++i; }
        else if (next == QLatin1Char('\\')) { out += QLatin1Char('\\'); ++i; }
        else if (next == QLatin1Char(':')) { out += QLatin1Char(':'); ++i; }
        else { out += ch; }
    }
    return out;
}

bool parseProperties(const QByteArray &bytes, const QString &fileName, QMap<QString, QString> *out, QString *error)
{
    const QString text = QString::fromUtf8(bytes);
    if (hasNul(text)) {
        setError(error, i18n::text("packmeta.common.invalid_chars").arg(fileName));
        return false;
    }
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i);
        if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char('!')))
            continue;
        int sep = line.indexOf(QLatin1Char('='));
        if (sep < 0) sep = line.indexOf(QLatin1Char(':'));
        if (sep <= 0) {
            setError(error, i18n::text("packmeta.kv.malformed_line_short").arg(fileName).arg(i + 1));
            return false;
        }
        const QString key = line.left(sep).trimmed();
        const QString value = line.mid(sep + 1).trimmed();
        if (key.isEmpty()) continue;
        out->insert(key, value);
    }
    return true;
}

bool parseMultiMc(const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("MultiMC/Prism");

    QMap<QString, QString> props;
    bool hasCfg = false;
    if (!probeBase(c, QStringLiteral("instance.cfg"), &hasCfg, error)) return false;
    if (hasCfg) {
        QByteArray raw;
        if (!readTextFile(c.abs(QStringLiteral("instance.cfg")), kMaxMetaTextBytes, QStringLiteral("instance.cfg"), &raw, error))
            return false;
        if (!parseProperties(raw, QStringLiteral("instance.cfg"), &props, error)) return false;
    }

    // 实例脚本不在支持范围内：不能确定其作用，直接拒绝而不是静默忽略。
    for (const QString &scriptKey : {QStringLiteral("PreLaunchCommand"), QStringLiteral("PostExitCommand"),
                                     QStringLiteral("WrapperCommand")}) {
        if (!props.value(scriptKey).trimmed().isEmpty()) {
            setError(error, i18n::text("packmeta.multimc.unsupported_script").arg(scriptKey));
            return false;
        }
    }
    if (props.contains(QStringLiteral("InstanceType"))) {
        const QString type = props.value(QStringLiteral("InstanceType")).trimmed();
        if (type.compare(QStringLiteral("OneSix"), Qt::CaseInsensitive) != 0) {
            setError(error, i18n::text("packmeta.multimc.unsupported_instance_type").arg(type));
            return false;
        }
    }

    // name / icon / notes / version
    QString name = props.contains(QStringLiteral("name")) ? unescapeProperties(props.value(QStringLiteral("name"))) : QString();
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;
    manifest->icon = cleanIcon(props.value(QStringLiteral("iconKey")));
    if (props.contains(QStringLiteral("notes"))) {
        const QString notes = unescapeProperties(props.value(QStringLiteral("notes")));
        if (!descriptionField(notes, i18n::text("packmeta.label.pack_description"), &manifest->description, error)) return false;
    }
    if (props.contains(QStringLiteral("ManagedPackVersionName"))) {
        const QString version = props.value(QStringLiteral("ManagedPackVersionName")).trimmed();
        if (!textField(version, i18n::text("packmeta.label.pack_version"), &manifest->version, error)) return false;
    }

    // mmc-pack.json 组件
    bool hasMmc = false;
    if (!probeBase(c, QStringLiteral("mmc-pack.json"), &hasMmc, error)) return false;
    QStringList loaderKeys;
    QMap<QString, QString> loaderVersions;
    bool optifineSeen = false;
    QString minecraft;
    if (hasMmc) {
        QJsonObject pack;
        if (!loadJsonObject(c.abs(QStringLiteral("mmc-pack.json")), c.rel(QStringLiteral("mmc-pack.json")), &pack, error))
            return false;
        const QJsonValue componentsValue = pack.value(QStringLiteral("components"));
        if (!componentsValue.isArray()) {
            setError(error, i18n::text("packmeta.multimc.missing_components"));
            return false;
        }
        const QJsonArray components = componentsValue.toArray();
        for (const QJsonValue &value : components) {
            if (!value.isObject()) {
                setError(error, i18n::text("packmeta.multimc.invalid_component_entry"));
                return false;
            }
            const QJsonObject component = value.toObject();
            const QString uid = component.value(QStringLiteral("uid")).toString().trimmed();
            const QString version = component.value(QStringLiteral("version")).toString().trimmed();
            if (uid.isEmpty()) {
                setError(error, i18n::text("packmeta.multimc.component_missing_uid"));
                return false;
            }
            const QString lower = uid.toLower();
            if (lower == QStringLiteral("net.minecraft")) {
                if (!minecraft.isEmpty()) {
                    setError(error, i18n::text("packmeta.multimc.duplicate_minecraft"));
                    return false;
                }
                minecraft = version;
                continue;
            }
            if (lower.contains(QStringLiteral("optifine"))) { optifineSeen = true; continue; }
            if (lower == QStringLiteral("org.lwjgl") || lower == QStringLiteral("org.lwjgl3")
                || lower == QStringLiteral("net.fabricmc.intermediary") || lower == QStringLiteral("org.quiltmc.hashed"))
                continue;
            QString key;
            if (lower == QStringLiteral("net.minecraftforge")) key = QStringLiteral("forge");
            else if (lower == QStringLiteral("net.neoforged") || lower == QStringLiteral("net.neoforged.neoforge"))
                key = QStringLiteral("neoforge");
            else if (lower == QStringLiteral("net.fabricmc.fabric-loader")) key = QStringLiteral("fabric");
            else if (lower == QStringLiteral("org.quiltmc.quilt-loader")) key = QStringLiteral("quilt");
            else if (lower == QStringLiteral("com.mumfrey.liteloader")) key = QStringLiteral("liteloader");
            else if (lower == QStringLiteral("net.legacyfabric.legacy-fabric-loader")
                     || lower == QStringLiteral("net.fabricmc.legacy-fabric-loader"))
                key = QStringLiteral("legacyfabric");
            if (key.isEmpty()) {
                manifest->warnings.append(i18n::text("packmeta.multimc.unknown_component_ignored").arg(uid));
                continue;
            }
            if (loaderKeys.contains(key)) {
                setError(error, i18n::text("packmeta.multimc.duplicate_loader").arg(uid));
                return false;
            }
            if (version.isEmpty()) {
                setError(error, i18n::text("packmeta.multimc.loader_version_unlocked").arg(uid));
                return false;
            }
            loaderKeys.append(key);
            loaderVersions.insert(key, version);
        }
        if (minecraft.isEmpty()) {
            setError(error, i18n::text("packmeta.multimc.missing_game_version"));
            return false;
        }
    } else {
        minecraft = props.value(QStringLiteral("IntendedVersion")).trimmed();
        if (minecraft.isEmpty()) {
            setError(error, i18n::text("packmeta.multimc.missing_game_source"));
            return false;
        }
    }
    if (!setMinecraftField(manifest, minecraft, i18n::text("packmeta.label.format_multimc"), error)) return false;
    if (optifineSeen)
        manifest->warnings.append(i18n::text("packmeta.warning.optifine_multimc"));
    if (loaderKeys.isEmpty()) {
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
    } else if (loaderKeys.size() > 1) {
        QStringList names;
        for (const QString &key : std::as_const(loaderKeys)) names << loaderDisplayName(key);
        setError(error, i18n::text("packmeta.loader.multiple").arg(names.join(i18n::text("packmeta.common.list_separator"))));
        return false;
    } else {
        if (!setLoaderField(manifest, loaderKeys.first(), loaderVersions.value(loaderKeys.first()),
                            i18n::text("packmeta.label.format_multimc"), error))
            return false;
    }

    // 游戏目录：优先 .minecraft，其次 minecraft。
    bool hasDot = false, hasPlain = false;
    if (!probeDir(c, QStringLiteral(".minecraft"), &hasDot, error)) return false;
    if (!probeDir(c, QStringLiteral("minecraft"), &hasPlain, error)) return false;
    QMap<QString, File> localMap;
    if (hasDot) {
        if (hasPlain)
            manifest->warnings.append(i18n::text("packmeta.multimc.both_dirs_dot"));
        if (!collectOverrideDir(c, QStringLiteral(".minecraft"), QString(), false, &localMap, error)) return false;
    } else if (hasPlain) {
        if (!collectOverrideDir(c, QStringLiteral("minecraft"), QString(), false, &localMap, error)) return false;
    } else {
        manifest->warnings.append(i18n::text("packmeta.multimc.no_game_dirs"));
    }
    QMap<QString, File> remoteMap;
    QList<File> empty;
    return finishFiles(manifest, localMap, remoteMap, empty, error);
}

// ---------------- HMCL ----------------

struct VersionLoaderInfo {
    QString key;
    QString version;
    bool optifine = false;
};

bool detectLoaderFromVersionJson(const QJsonObject &obj, QString *key, QString *version, bool *optifine,
                                 QString *error)
{
    QMap<QString, QString> primary;
    QMap<QString, QString> fallback;
    bool optifineSeen = false;

    const QJsonValue patchesValue = obj.value(QStringLiteral("patches"));
    if (patchesValue.isArray()) {
        for (const QJsonValue &value : patchesValue.toArray()) {
            if (!value.isObject()) continue;
            const QJsonObject patch = value.toObject();
            const QString id = patch.value(QStringLiteral("id")).toString().trimmed();
            const QString ver = patch.value(QStringLiteral("version")).toString().trimmed();
            if (id.isEmpty()) continue;
            if (id.toLower().contains(QStringLiteral("optifine"))) { optifineSeen = true; continue; }
            if (id.compare(QStringLiteral("net.minecraft"), Qt::CaseInsensitive) == 0
                || id.compare(QStringLiteral("game"), Qt::CaseInsensitive) == 0)
                continue;
            QString mapped = loaderKeyFromPatchId(id);
            if (mapped.isEmpty()) mapped = loaderKeyFromName(id);
            if (mapped.isEmpty() || mapped == QStringLiteral("none")) continue;
            if (!primary.contains(mapped) || primary.value(mapped).isEmpty()) primary.insert(mapped, ver);
        }
    }

    const QJsonValue librariesValue = obj.value(QStringLiteral("libraries"));
    if (librariesValue.isArray()) {
        for (const QJsonValue &value : librariesValue.toArray()) {
            if (!value.isObject()) continue;
            const QString rawName = value.toObject().value(QStringLiteral("name")).toString().trimmed();
            const QStringList parts = rawName.split(QLatin1Char(':'));
            if (parts.size() < 3) continue;
            const QString group = parts.at(0);
            const QString artifact = parts.at(1);
            const QString ver = parts.at(2);
            auto putPrimary = [&](const QString &loaderKey) {
                if (!primary.contains(loaderKey) || primary.value(loaderKey).isEmpty()) primary.insert(loaderKey, ver);
            };
            auto putFallback = [&](const QString &loaderKey) {
                if (!fallback.contains(loaderKey) || fallback.value(loaderKey).isEmpty()) fallback.insert(loaderKey, ver);
            };
            if (group == QStringLiteral("net.fabricmc") && artifact == QStringLiteral("fabric-loader"))
                putPrimary(QStringLiteral("fabric"));
            else if (group == QStringLiteral("org.quiltmc") && artifact == QStringLiteral("quilt-loader"))
                putPrimary(QStringLiteral("quilt"));
            else if (group == QStringLiteral("net.minecraftforge") && artifact == QStringLiteral("forge"))
                putPrimary(QStringLiteral("forge"));
            else if (group == QStringLiteral("net.minecraftforge")
                     && (artifact == QStringLiteral("fmlloader") || artifact == QStringLiteral("minecraftforge")))
                putFallback(QStringLiteral("forge"));
            else if (group == QStringLiteral("net.neoforged")
                     && (artifact == QStringLiteral("neoforge") || artifact == QStringLiteral("forge")))
                putPrimary(QStringLiteral("neoforge"));
            else if (group == QStringLiteral("net.neoforged.fancymodloader")
                     && (artifact == QStringLiteral("loader") || artifact == QStringLiteral("core")))
                putFallback(QStringLiteral("neoforge"));
            else if (group == QStringLiteral("com.mumfrey") && artifact == QStringLiteral("liteloader"))
                putPrimary(QStringLiteral("liteloader"));
            else if ((group == QStringLiteral("net.legacyfabric")
                      || group == QStringLiteral("net.fabricmc"))
                     && artifact == QStringLiteral("legacy-fabric-loader"))
                putPrimary(QStringLiteral("legacyfabric"));
        }
    }

    QStringList keys;
    for (auto it = primary.cbegin(); it != primary.cend(); ++it)
        if (!keys.contains(it.key())) keys.append(it.key());
    for (auto it = fallback.cbegin(); it != fallback.cend(); ++it)
        if (!keys.contains(it.key())) keys.append(it.key());
    if (optifine) *optifine = optifineSeen;
    if (keys.isEmpty()) {
        key->clear();
        version->clear();
        return true;
    }
    if (keys.size() > 1) {
        QStringList names;
        for (const QString &k : std::as_const(keys)) names << loaderDisplayName(k);
        setError(error, i18n::text("packmeta.loader.multiple").arg(names.join(i18n::text("packmeta.common.list_separator"))));
        return false;
    }
    *key = keys.first();
    QString chosen = primary.value(*key).trimmed();
    if (chosen.isEmpty()) chosen = fallback.value(*key).trimmed();
    *version = chosen;
    return true;
}

bool parseHmcl(const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("HMCL");

    QJsonObject modpack;
    bool hasModpack = false;
    if (!readOptionalJson(c, QStringLiteral("modpack.json"), &modpack, &hasModpack, error, nullptr)) return false;

    QJsonObject rootPack;
    bool hasRootPack = false;
    if (!readOptionalJson(c, QStringLiteral("pack.json"), &rootPack, &hasRootPack, error, nullptr)) return false;

    QJsonObject gamePack;
    bool hasGamePack = false;
    if (!readOptionalJson(c, QStringLiteral("minecraft/pack.json"), &gamePack, &hasGamePack, error, nullptr)) return false;

    if (!hasModpack && !hasRootPack && !hasGamePack) {
        setError(error, i18n::text("packmeta.hmcl.missing_manifest"));
        return false;
    }

    // 名称 / 版本 / 描述 / 图标
    auto firstString = [](const QJsonObject &a, const QString &ka, const QJsonObject &b, const QString &kb,
                          const QJsonObject &d, const QString &kd) -> QString {
        for (const auto &pair : {qMakePair(&a, ka), qMakePair(&b, kb), qMakePair(&d, kd)}) {
            if (!pair.first->isEmpty()) {
                const QJsonValue value = pair.first->value(pair.second);
                if (value.isString()) return value.toString();
            }
        }
        return QString();
    };
    static const QJsonObject emptyObject;
    const QJsonObject &rootRef = hasRootPack ? rootPack : emptyObject;

    QString name = firstString(modpack, QStringLiteral("name"), rootRef, QStringLiteral("name"), emptyObject, QString());
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;

    QString version = firstString(modpack, QStringLiteral("version"), rootRef, QStringLiteral("version"), emptyObject, QString());
    if (!textField(version, i18n::text("packmeta.label.pack_version"), &manifest->version, error)) return false;

    QString description = firstString(modpack, QStringLiteral("description"), rootRef, QStringLiteral("description"), emptyObject, QString());
    if (!descriptionField(description, i18n::text("packmeta.label.pack_description"), &manifest->description, error)) return false;

    const QString iconRaw = firstString(modpack, QStringLiteral("icon"), rootRef, QStringLiteral("icon"), emptyObject, QString());
    manifest->icon = cleanIcon(iconRaw);

    // 游戏版本
    QString minecraft = firstString(modpack, QStringLiteral("gameVersion"), modpack, QStringLiteral("gameVersionId"),
                                    modpack, QStringLiteral("minecraft"));
    if (minecraft.trimmed().isEmpty()) {
        if (!hasGamePack) {
            const QJsonValue mv = modpack.value(QStringLiteral("minecraft"));
            if (mv.isString()) minecraft = mv.toString();
        }
    }
    if (hasGamePack) {
        const QJsonObject game = gamePack;
        const QJsonValue jar = game.value(QStringLiteral("jar"));
        if (minecraft.trimmed().isEmpty()) {
            if (jar.isString()) minecraft = jar.toString();
            else if (jar.isObject()) minecraft = jar.toObject().value(QStringLiteral("id")).toString();
        }
    }
    if (minecraft.trimmed().isEmpty())
        minecraft = firstString(rootRef, QStringLiteral("gameVersion"), rootRef, QStringLiteral("gameVersionId"),
                                rootRef, QStringLiteral("minecraft"));
    if (minecraft.trimmed().isEmpty()) {
        setError(error, i18n::text("packmeta.hmcl.missing_game_version"));
        return false;
    }
    if (!setMinecraftField(manifest, minecraft, i18n::text("packmeta.label.format_hmcl"), error)) return false;

    // 加载器：优先 modpack.json 的显式字段，否则从 pack.json 的库/补丁识别
    bool loaderDone = false;
    bool optifineSeen = false;
    const QStringList loaderFieldNames{QStringLiteral("modLoader"), QStringLiteral("loader"), QStringLiteral("modLoaderType")};
    for (const QString &field : loaderFieldNames) {
        const QJsonValue value = modpack.value(field);
        if (value.isString() && !value.toString().trimmed().isEmpty()) {
            const QString raw = value.toString().trimmed();
            const QString key = loaderKeyFromName(raw);
            if (key.isEmpty()) {
                if (raw.toLower().contains(QStringLiteral("optifine"))) {
                    optifineSeen = true;
                    continue;
                }
                setError(error, i18n::text("packmeta.hmcl.unsupported_loader").arg(raw));
                return false;
            }
            QString loaderVersion;
            for (const QString &vf : {QStringLiteral("modLoaderVersion"), QStringLiteral("loaderVersion")}) {
                const QJsonValue v = modpack.value(vf);
                if (v.isString()) { loaderVersion = v.toString(); break; }
            }
            if (!setLoaderField(manifest, key, loaderVersion, i18n::text("packmeta.label.format_hmcl"), error)) return false;
            loaderDone = true;
            break;
        }
    }
    if (!loaderDone) {
        QString key;
        QString versionText;
        for (const QJsonObject *source : {&gamePack, &rootPack}) {
            if (!hasGamePack && source == &gamePack) continue;
            if (!hasRootPack && source == &rootPack) continue;
            bool opti = false;
            if (!detectLoaderFromVersionJson(*source, &key, &versionText, &opti, error)) return false;
            optifineSeen = optifineSeen || opti;
            if (!key.isEmpty()) {
                if (!setLoaderField(manifest, key, versionText, i18n::text("packmeta.label.format_hmcl"), error)) return false;
                loaderDone = true;
                break;
            }
        }
        QString explicitKey;
        if (!loaderDone) {
            for (const QJsonObject *source : {static_cast<const QJsonObject *>(&modpack), &rootRef}) {
                if (source == &modpack && !hasModpack) continue;
                if (source == &rootRef && !hasRootPack) continue;
                for (const QString &field : {QStringLiteral("modLoader"), QStringLiteral("loader")}) {
                    const QJsonValue v = source->value(field);
                    if (v.isString() && !v.toString().trimmed().isEmpty()) {
                        explicitKey = loaderKeyFromName(v.toString());
                        if (explicitKey.isEmpty()) {
                            setError(error, i18n::text("packmeta.hmcl.unsupported_loader").arg(v.toString()));
                            return false;
                        }
                        if (explicitKey != QStringLiteral("none")) {
                            QString lv;
                            for (const QString &vf : {QStringLiteral("modLoaderVersion"), QStringLiteral("loaderVersion")}) {
                                const QJsonValue lvv = source->value(vf);
                                if (lvv.isString()) { lv = lvv.toString(); break; }
                            }
                            if (!setLoaderField(manifest, explicitKey, lv, i18n::text("packmeta.label.format_hmcl"), error))
                                return false;
                            loaderDone = true;
                        }
                        break;
                    }
                }
                if (loaderDone || !explicitKey.isEmpty()) break;
            }
        }
        if (!loaderDone) {
            manifest->loader = QStringLiteral("none");
            manifest->loaderVersion.clear();
        }
    }
    if (optifineSeen)
        manifest->warnings.append(i18n::text("packmeta.warning.optifine"));

    // 覆盖目录：minecraft/（排除 pack.json），其次 .minecraft/，其次 overrides/
    bool hasMc = false, hasDotMc = false, hasOverrides = false;
    if (!probeDir(c, QStringLiteral("minecraft"), &hasMc, error)) return false;
    if (!probeDir(c, QStringLiteral(".minecraft"), &hasDotMc, error)) return false;
    if (!probeDir(c, QStringLiteral("overrides"), &hasOverrides, error)) return false;
    QMap<QString, File> localMap;
    if (hasMc) {
        if (hasDotMc)
            manifest->warnings.append(i18n::text("packmeta.hmcl.both_dirs"));
        if (!collectOverrideDir(c, QStringLiteral("minecraft"), QStringLiteral("pack.json"), false, &localMap, error))
            return false;
    } else if (hasDotMc) {
        if (!collectOverrideDir(c, QStringLiteral(".minecraft"), QString(), false, &localMap, error)) return false;
    } else if (hasOverrides) {
        if (!collectOverrideDir(c, QStringLiteral("overrides"), QString(), false, &localMap, error)) return false;
    } else {
        manifest->warnings.append(i18n::text("packmeta.hmcl.no_game_dir"));
    }
    QMap<QString, File> remoteMap;
    QList<File> empty;
    return finishFiles(manifest, localMap, remoteMap, empty, error);
}

// ---------------- 通用 JSON 清单辅助 ----------------

bool parsePositiveId(const QJsonValue &value, qint64 *out)
{
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (!(number >= 1.0) || number > 9007199254740992.0 || std::floor(number) != number) return false;
        *out = static_cast<qint64>(number);
        return true;
    }
    if (value.isString()) {
        const QString text = value.toString().trimmed();
        if (text.isEmpty() || text.size() > 18) return false;
        for (const QChar ch : text) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) return false;
        }
        bool ok = false;
        const qint64 number = text.toLongLong(&ok);
        if (!ok || number <= 0) return false;
        *out = number;
        return true;
    }
    return false;
}

bool firstPositiveId(const QJsonObject &obj, const QStringList &keys, qint64 *out)
{
    for (const QString &key : keys) {
        if (!obj.contains(key)) continue;
        if (parsePositiveId(obj.value(key), out)) return true;
    }
    return false;
}

bool parseHashes(const QJsonObject &obj, const QString &label, File *file, QString *error)
{
    auto take = [&](const QJsonValue &value, int length, const QString &name, QString *slot) -> bool {
        if (value.isUndefined() || value.isNull()) return true;
        if (!value.isString()) {
            setError(error, i18n::text("packmeta.file.hash_not_string").arg(label, name));
            return false;
        }
        const QString text = value.toString().trimmed();
        if (text.isEmpty()) return true;
        if (!validHex(text, length)) {
            setError(error, i18n::text("packmeta.file.hash_invalid").arg(label, name));
            return false;
        }
        *slot = text.toLower();
        return true;
    };
    if (!take(obj.value(QStringLiteral("sha1")), 40, QStringLiteral("SHA-1"), &file->sha1)
        || !take(obj.value(QStringLiteral("sha256")), 64, QStringLiteral("SHA-256"), &file->sha256)
        || !take(obj.value(QStringLiteral("sha512")), 128, QStringLiteral("SHA-512"), &file->sha512))
        return false;
    const QJsonValue hashesValue = obj.value(QStringLiteral("hashes"));
    if (!hashesValue.isUndefined() && !hashesValue.isNull()) {
        if (!hashesValue.isObject()) {
            setError(error, i18n::text("packmeta.file.hashes_not_object").arg(label));
            return false;
        }
        const QJsonObject hashes = hashesValue.toObject();
        if (!take(hashes.value(QStringLiteral("sha1")), 40, QStringLiteral("SHA-1"), &file->sha1)
            || !take(hashes.value(QStringLiteral("sha256")), 64, QStringLiteral("SHA-256"), &file->sha256)
            || !take(hashes.value(QStringLiteral("sha512")), 128, QStringLiteral("SHA-512"), &file->sha512))
            return false;
    }
    return true;
}

bool parseSize(const QJsonObject &obj, const QString &label, qint64 *size, QString *error)
{
    QJsonValue value = obj.value(QStringLiteral("size"));
    if (value.isUndefined() || value.isNull()) value = obj.value(QStringLiteral("fileSize"));
    if (value.isUndefined() || value.isNull()) {
        *size = -1;
        return true;
    }
    if (!value.isDouble()) {
        setError(error, i18n::text("packmeta.file.size_not_number").arg(label));
        return false;
    }
    const double number = value.toDouble();
    if (!(number >= 0.0) || number > static_cast<double>(kMaxItemBytes) || std::floor(number) != number) {
        setError(error, i18n::text("packmeta.file.size_invalid").arg(label));
        return false;
    }
    *size = static_cast<qint64>(number);
    return true;
}

// 从 url / urls / downloads 中收集 HTTPS 下载地址；忽略不安全的地址。
QList<QString> collectUrls(const QJsonObject &obj)
{
    QList<QString> out;
    auto add = [&](const QJsonValue &value) {
        if (value.isString()) {
            const QString text = value.toString().trimmed();
            if (validHttpsUrl(text) && !out.contains(text)) out.append(text);
        } else if (value.isArray()) {
            for (const QJsonValue &item : value.toArray()) {
                if (!item.isString()) continue;
                const QString text = item.toString().trimmed();
                if (validHttpsUrl(text) && !out.contains(text)) out.append(text);
            }
        }
    };
    add(obj.value(QStringLiteral("url")));
    add(obj.value(QStringLiteral("urls")));
    add(obj.value(QStringLiteral("downloads")));
    return out;
}

bool singleFileName(const QString &raw, const QString &label, QString *out, QString *error)
{
    const QString text = raw.trimmed();
    if (text.isEmpty() || text.contains(QLatin1Char('/')) || text.contains(QLatin1Char('\\')) || !safePath(text)) {
        setError(error, i18n::text("packmeta.file.unsafe_name").arg(label, raw));
        return false;
    }
    *out = text;
    return true;
}

// ---------------- CurseForge ----------------

bool parseCurseForge(const QJsonObject &obj, const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("CurseForge");

    const QString type = obj.value(QStringLiteral("manifestType")).toString().trimmed();
    if (!type.isEmpty() && type != QStringLiteral("minecraftModpack")) {
        setError(error, i18n::text("packmeta.curseforge.unsupported_manifest_type").arg(type));
        return false;
    }
    if (obj.contains(QStringLiteral("manifestVersion"))) {
        const QJsonValue versionValue = obj.value(QStringLiteral("manifestVersion"));
        if (versionValue.isDouble() && versionValue.toDouble() != 1.0) {
            setError(error, i18n::text("packmeta.curseforge.unsupported_manifest_version").arg(versionValue.toDouble()));
            return false;
        }
    }

    QString name = obj.value(QStringLiteral("name")).toString();
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;
    if (!textField(obj.value(QStringLiteral("version")).toString(), i18n::text("packmeta.label.pack_version"), &manifest->version, error))
        return false;
    if (obj.value(QStringLiteral("description")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("description")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    }
    manifest->icon = cleanIcon(obj.value(QStringLiteral("icon")).toString());

    const QJsonValue minecraftValue = obj.value(QStringLiteral("minecraft"));
    if (!minecraftValue.isObject()) {
        setError(error, i18n::text("packmeta.curseforge.missing_minecraft"));
        return false;
    }
    const QJsonObject minecraftObj = minecraftValue.toObject();
    if (!setMinecraftField(manifest, minecraftObj.value(QStringLiteral("version")).toString(),
                           i18n::text("packmeta.label.format_curseforge"), error))
        return false;

    // 模组加载器：取 primary，否则取第一个可识别的。
    struct LoaderEntry { QString key; QString raw; bool primary = false; bool known = false; QString id; };
    QList<LoaderEntry> loaders;
    const QJsonValue modLoadersValue = minecraftObj.value(QStringLiteral("modLoaders"));
    if (!modLoadersValue.isUndefined() && !modLoadersValue.isNull() && !modLoadersValue.isArray()) {
        setError(error, i18n::text("packmeta.curseforge.modloaders_not_array"));
        return false;
    }
    for (const QJsonValue &value : modLoadersValue.toArray()) {
        if (!value.isObject()) {
            setError(error, i18n::text("packmeta.curseforge.invalid_modloader_entry"));
            return false;
        }
        const QJsonObject loader = value.toObject();
        const QString id = loader.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty()) {
            setError(error, i18n::text("packmeta.curseforge.modloader_missing_id"));
            return false;
        }
        LoaderEntry entry;
        entry.id = id;
        entry.primary = loader.value(QStringLiteral("primary")).toBool(false);
        const int dash = id.indexOf(QLatin1Char('-'));
        if (dash > 0) {
            const QString prefix = id.left(dash).toLower();
            const QString rest = id.mid(dash + 1).trimmed();
            if (prefix == QStringLiteral("forge")) entry.key = QStringLiteral("forge");
            else if (prefix == QStringLiteral("neoforge")) entry.key = QStringLiteral("neoforge");
            else if (prefix == QStringLiteral("fabric") || prefix == QStringLiteral("fabric-loader"))
                entry.key = QStringLiteral("fabric");
            else if (prefix == QStringLiteral("quilt") || prefix == QStringLiteral("quilt-loader"))
                entry.key = QStringLiteral("quilt");
            else if (prefix == QStringLiteral("liteloader")) entry.key = QStringLiteral("liteloader");
            else if (prefix == QStringLiteral("legacyfabric") || prefix == QStringLiteral("legacy-fabric"))
                entry.key = QStringLiteral("legacyfabric");
            entry.known = !entry.key.isEmpty();
            entry.raw = rest;
        }
        loaders.append(entry);
    }
    LoaderEntry chosen;
    bool haveChosen = false;
    for (const LoaderEntry &entry : std::as_const(loaders)) {
        if (entry.primary) {
            if (!entry.known) {
                setError(error, i18n::text("packmeta.curseforge.unsupported_loader").arg(entry.id));
                return false;
            }
            chosen = entry;
            haveChosen = true;
            break;
        }
    }
    if (!haveChosen) {
        for (const LoaderEntry &entry : std::as_const(loaders)) {
            if (entry.known) { chosen = entry; haveChosen = true; break; }
        }
        if (!haveChosen && !loaders.isEmpty()) {
            setError(error, i18n::text("packmeta.curseforge.unsupported_loader").arg(loaders.first().id));
            return false;
        }
    }
    if (haveChosen) {
        int knownCount = 0;
        for (const LoaderEntry &entry : std::as_const(loaders)) if (entry.known) ++knownCount;
        if (knownCount > 1)
            manifest->warnings.append(i18n::text("packmeta.curseforge.multiple_loaders").arg(loaderDisplayName(chosen.key)));
        if (!setLoaderField(manifest, chosen.key, chosen.raw, i18n::text("packmeta.label.format_curseforge"), error)) return false;
    } else {
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
    }

    // overrides 目录
    QString overridesDir = QStringLiteral("overrides");
    const QJsonValue overridesValue = obj.value(QStringLiteral("overrides"));
    if (overridesValue.isString()) {
        QString raw = overridesValue.toString().trimmed();
        while (raw.endsWith(QLatin1Char('/'))) raw.chop(1);
        if (!raw.isEmpty()) {
            if (!safePath(raw)) {
                setError(error, i18n::text("packmeta.curseforge.unsafe_overrides").arg(overridesValue.toString()));
                return false;
            }
            overridesDir = raw;
        }
    } else if (!overridesValue.isUndefined() && !overridesValue.isNull()) {
        setError(error, i18n::text("packmeta.curseforge.overrides_not_string"));
        return false;
    }
    QMap<QString, File> localMap;
    if (!collectOverrideDir(c, overridesDir, QString(), false, &localMap, error)) return false;

    // files
    const QJsonValue filesValue = obj.value(QStringLiteral("files"));
    if (!filesValue.isArray()) {
        setError(error, i18n::text("packmeta.curseforge.missing_files"));
        return false;
    }
    QMap<QString, File> remoteMap;
    QList<File> emptyRemote;
    const QJsonArray files = filesValue.toArray();
    for (int i = 0; i < files.size(); ++i) {
        if (!files.at(i).isObject()) {
            setError(error, i18n::text("packmeta.curseforge.invalid_file_entry").arg(i + 1));
            return false;
        }
        const QJsonObject entry = files.at(i).toObject();
        const QString label = i18n::text("packmeta.label.cf_file").arg(i + 1);
        qint64 projectId = 0, fileId = 0;
        if (!firstPositiveId(entry, {QStringLiteral("projectID"), QStringLiteral("projectId"), QStringLiteral("project_id")}, &projectId)
            || !firstPositiveId(entry, {QStringLiteral("fileID"), QStringLiteral("fileId"), QStringLiteral("file_id")}, &fileId)) {
            setError(error, i18n::text("packmeta.file.missing_project_file_id").arg(label));
            return false;
        }
        File file;
        file.platform = QStringLiteral("curseforge");
        file.projectId = QString::number(projectId);
        file.versionId = QString::number(fileId);
        file.required = entry.value(QStringLiteral("required")).toBool(true);
        const QJsonValue fileNameValue = entry.contains(QStringLiteral("fileName"))
            ? entry.value(QStringLiteral("fileName")) : entry.value(QStringLiteral("filename"));
        if (fileNameValue.isString() && !fileNameValue.toString().trimmed().isEmpty()) {
            QString fileName;
            if (!singleFileName(fileNameValue.toString(), label, &fileName, error)) return false;
            file.path = QStringLiteral("mods/") + fileName;
            file.title = fileName;
        }
        file.urls = collectUrls(entry);
        if (!parseHashes(entry, label, &file, error)) return false;
        if (!parseSize(entry, label, &file.size, error)) return false;
        if (!file.path.isEmpty()) {
            const QString key = normKey(file.path);
            if (localMap.contains(key)) continue; // 本地覆盖优先
            if (!appendRemote(file, &remoteMap, &emptyRemote, error)) return false;
        } else {
            emptyRemote.append(file);
        }
    }
    return finishFiles(manifest, localMap, remoteMap, emptyRemote, error);
}

// ---------------- Modrinth ----------------

bool parseModrinth(const QJsonObject &obj, const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("Modrinth");

    if (obj.contains(QStringLiteral("formatVersion"))) {
        const QJsonValue value = obj.value(QStringLiteral("formatVersion"));
        if (!value.isDouble() || value.toDouble() != 1.0) {
            setError(error, i18n::text("packmeta.modrinth.unsupported_format_version"));
            return false;
        }
    }
    if (obj.contains(QStringLiteral("game"))) {
        const QJsonValue value = obj.value(QStringLiteral("game"));
        if (!value.isString() || value.toString().trimmed() != QStringLiteral("minecraft")) {
            setError(error, i18n::text("packmeta.modrinth.unsupported_game").arg(value.toString()));
            return false;
        }
    }
    QString name = obj.value(QStringLiteral("name")).toString();
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;
    if (!textField(obj.value(QStringLiteral("versionId")).toString(), i18n::text("packmeta.label.pack_version"), &manifest->version, error))
        return false;
    if (obj.value(QStringLiteral("summary")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("summary")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    }
    manifest->icon = cleanIcon(obj.value(QStringLiteral("icon")).toString());

    const QJsonValue dependenciesValue = obj.value(QStringLiteral("dependencies"));
    if (!dependenciesValue.isObject()) {
        setError(error, i18n::text("packmeta.modrinth.missing_dependencies"));
        return false;
    }
    const QJsonObject dependencies = dependenciesValue.toObject();
    const QJsonValue minecraftValue = dependencies.value(QStringLiteral("minecraft"));
    if (!minecraftValue.isString() || minecraftValue.toString().trimmed().isEmpty()) {
        setError(error, i18n::text("packmeta.modrinth.missing_game_version"));
        return false;
    }
    if (!setMinecraftField(manifest, minecraftValue.toString(), i18n::text("packmeta.label.format_modrinth"), error)) return false;

    QList<QPair<QString, QString>> loaders;
    for (auto it = dependencies.constBegin(); it != dependencies.constEnd(); ++it) {
        const QString depKey = it.key();
        QString loaderKey;
        if (depKey == QStringLiteral("forge")) loaderKey = QStringLiteral("forge");
        else if (depKey == QStringLiteral("neoforge")) loaderKey = QStringLiteral("neoforge");
        else if (depKey == QStringLiteral("fabric-loader")) loaderKey = QStringLiteral("fabric");
        else if (depKey == QStringLiteral("quilt-loader")) loaderKey = QStringLiteral("quilt");
        else if (depKey == QStringLiteral("liteloader")) loaderKey = QStringLiteral("liteloader");
        else if (depKey == QStringLiteral("legacyfabric-loader") || depKey == QStringLiteral("legacy-fabric-loader"))
            loaderKey = QStringLiteral("legacyfabric");
        if (loaderKey.isEmpty()) continue;
        if (!it.value().isString()) {
            setError(error, i18n::text("packmeta.modrinth.invalid_loader_version").arg(depKey));
            return false;
        }
        loaders.append({loaderKey, it.value().toString()});
    }
    if (loaders.size() > 1) {
        QStringList names;
        for (const auto &loader : std::as_const(loaders)) names << loaderDisplayName(loader.first);
        setError(error, i18n::text("packmeta.modrinth.multiple_loaders").arg(names.join(i18n::text("packmeta.common.list_separator"))));
        return false;
    }
    if (loaders.isEmpty()) {
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
    } else if (!setLoaderField(manifest, loaders.first().first, loaders.first().second,
                               i18n::text("packmeta.label.format_modrinth"), error)) {
        return false;
    }

    // overrides：overrides 先应用，client-overrides 优先级更高；server-overrides 属于服务端，忽略。
    QMap<QString, File> localMap;
    if (!collectOverrideDir(c, QStringLiteral("overrides"), QString(), false, &localMap, error)) return false;
    if (!collectOverrideDir(c, QStringLiteral("client-overrides"), QString(), true, &localMap, error)) return false;

    const QJsonValue filesValue = obj.value(QStringLiteral("files"));
    if (!filesValue.isArray()) {
        setError(error, i18n::text("packmeta.modrinth.missing_files"));
        return false;
    }
    QMap<QString, File> remoteMap;
    QList<File> emptyRemote;
    const QJsonArray files = filesValue.toArray();
    for (int i = 0; i < files.size(); ++i) {
        if (!files.at(i).isObject()) {
            setError(error, i18n::text("packmeta.modrinth.invalid_file_entry").arg(i + 1));
            return false;
        }
        const QJsonObject entry = files.at(i).toObject();
        const QString label = i18n::text("packmeta.label.modrinth_file").arg(i + 1);
        const QString path = entry.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty()) {
            setError(error, i18n::text("packmeta.file.missing_path").arg(label));
            return false;
        }
        if (!safePath(path)) {
            setError(error, i18n::text("packmeta.file.unsafe_path").arg(label, path));
            return false;
        }
        if (!usableTarget(path)) {
            setError(error, i18n::text("packmeta.file.reserved_path").arg(label, path));
            return false;
        }
        const QString fullLabel = i18n::text("packmeta.common.name_with_detail").arg(label, path);

        bool required = true;
        const QJsonValue envValue = entry.value(QStringLiteral("env"));
        if (!envValue.isUndefined() && !envValue.isNull()) {
            if (!envValue.isObject()) {
                setError(error, i18n::text("packmeta.file.env_not_object").arg(fullLabel));
                return false;
            }
            const QJsonObject env = envValue.toObject();
            if (env.contains(QStringLiteral("client"))) {
                const QJsonValue clientValue = env.value(QStringLiteral("client"));
                if (!clientValue.isString()) {
                    setError(error, i18n::text("packmeta.file.env_client_invalid").arg(fullLabel));
                    return false;
                }
                const QString client = clientValue.toString().trimmed();
                if (client == QStringLiteral("unsupported")) continue; // 仅服务端需要
                if (client == QStringLiteral("optional") || client == QStringLiteral("optional")) required = false;
                else if (client == QStringLiteral("required") || client.isEmpty()) required = true;
                else {
                    setError(error, i18n::text("packmeta.file.env_client_invalid_value").arg(fullLabel, client));
                    return false;
                }
            }
        }

        File file;
        file.path = path;
        file.platform = QStringLiteral("modrinth");
        file.required = required;
        file.title = fileStem(path);

        const QJsonValue hashesValue = entry.value(QStringLiteral("hashes"));
        if (!hashesValue.isObject()) {
            setError(error, i18n::text("packmeta.file.missing_hashes").arg(fullLabel));
            return false;
        }
        if (!parseHashes(hashesValue.toObject(), fullLabel, &file, error)) return false;
        if (file.sha512.isEmpty()) {
            setError(error, i18n::text("packmeta.file.missing_sha512").arg(fullLabel));
            return false;
        }

        file.urls = collectUrls(entry);
        if (file.urls.isEmpty()) {
            setError(error, i18n::text("packmeta.file.missing_https_url").arg(fullLabel));
            return false;
        }
        if (!parseSize(entry, fullLabel, &file.size, error)) return false;

        const QString key = normKey(file.path);
        if (localMap.contains(key)) continue; // 本地 overrides 优先
        if (!appendRemote(file, &remoteMap, &emptyRemote, error)) return false;
    }
    return finishFiles(manifest, localMap, remoteMap, emptyRemote, error);
}

// ---------------- FTB App ----------------

// 直接 version.json 只有在具备 FTB 版本清单特征时才识别。
// FTB App 实例根会放一个只有 __comment 的 version.json 标记文件，它不算清单。
bool looksLikeFtbVersion(const QJsonObject &obj)
{
    const QJsonValue targetsValue = obj.value(QStringLiteral("targets"));
    if (!targetsValue.isArray()) return false;
    const QJsonArray targets = targetsValue.toArray();
    if (targets.isEmpty()) return false;
    bool gameOrLoader = false;
    for (const QJsonValue &value : targets) {
        if (!value.isObject()) return false;
        const QJsonObject target = value.toObject();
        const QString type = target.value(QStringLiteral("type")).toString().trimmed().toLower();
        const QString name = target.value(QStringLiteral("name")).toString().trimmed();
        if (type.isEmpty() || name.isEmpty()) return false;
        if (type == QStringLiteral("game") || type == QStringLiteral("modloader")) gameOrLoader = true;
    }
    if (!gameOrLoader) return false;
    if (!obj.value(QStringLiteral("files")).isArray()) return false;
    return true;
}

// 规范化 FTB 清单中的路径：只去掉合法开头 "./" 与结尾 "/"；
// 其余点号段（"."、".."、"..xxx"）、空段、绝对路径、反斜杠和盘符一律拒绝。
bool normalizeFtbPath(const QString &raw, bool *dirHint, QString *out)
{
    *dirHint = false;
    out->clear();
    const QString value = raw.trimmed();
    if (value.isEmpty() || hasControl(value)) return false;
    if (value.contains(QLatin1Char('\\')) || value.contains(QLatin1Char(':'))) return false;
    if (value.startsWith(QLatin1Char('/'))) return false;
    if (value == QStringLiteral("./")) {
        *dirHint = true;
        return true;
    }
    QString path = value;
    if (path.startsWith(QStringLiteral("./"))) path = path.mid(2);
    if (path.endsWith(QLatin1Char('/'))) {
        *dirHint = true;
        path.chop(1);
    }
    if (path.isEmpty() || path.startsWith(QLatin1Char('/')) || path.endsWith(QLatin1Char('/'))) return false;
    const QStringList parts = path.split(QLatin1Char('/'));
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral("..")) return false;
        if (part.startsWith(QStringLiteral(".."))) return false;
    }
    *out = path;
    return true;
}

bool validateFtbTarget(const QString &path, const QString &label, QString *error)
{
    if (path.isEmpty() || !safePath(path)) {
        setError(error, i18n::text("packmeta.file.unsafe_path").arg(label, path));
        return false;
    }
    if (path.section(QLatin1Char('/'), 0, 0).compare(QStringLiteral(".ftbapp"), Qt::CaseInsensitive) == 0) {
        setError(error, i18n::text("packmeta.file.ftb_internal_path").arg(label, path));
        return false;
    }
    if (!usableTarget(path)) {
        setError(error, i18n::text("packmeta.file.reserved_path").arg(label, path));
        return false;
    }
    return true;
}

bool ftbFileName(const QString &raw, const QString &label, QString *out, QString *error)
{
    const QString text = raw.trimmed();
    if (text.isEmpty() || text.startsWith(QStringLiteral("..")) || text.contains(QLatin1Char('/'))
        || text.contains(QLatin1Char('\\')) || text.contains(QLatin1Char(':')) || !safePath(text)) {
        setError(error, i18n::text("packmeta.file.unsafe_name").arg(label, raw));
        return false;
    }
    *out = text;
    return true;
}

// 把 FTB 的 path（目录或旧变体的完整路径）与 name（文件名或旧变体的显示名）合成目标路径。
bool resolveFtbEntryPath(const QJsonObject &entry, const QString &label, QString *path, QString *error)
{
    const QString rawPath = entry.value(QStringLiteral("path")).toString().trimmed();
    const QString rawName = entry.value(QStringLiteral("name")).toString().trimmed();
    if (rawPath.isEmpty()) {
        // 兼容只有 name 的旧写法：name 必须带相对路径，简单文件名缺少 path 时拒绝。
        if (rawName.isEmpty() || !rawName.contains(QLatin1Char('/'))) {
            setError(error, i18n::text("packmeta.file.missing_path").arg(label));
            return false;
        }
        bool dirHint = false;
        QString target;
        if (!normalizeFtbPath(rawName, &dirHint, &target) || dirHint || target.isEmpty()
            || !target.contains(QLatin1Char('/'))) {
            setError(error, i18n::text("packmeta.file.unsafe_path").arg(label, rawName));
            return false;
        }
        if (!validateFtbTarget(target, label, error)) return false;
        *path = target;
        return true;
    }

    bool dirHint = false;
    QString norm;
    if (!normalizeFtbPath(rawPath, &dirHint, &norm)) {
        setError(error, i18n::text("packmeta.file.unsafe_path").arg(label, rawPath));
        return false;
    }

    if (dirHint) {
        if (rawName.isEmpty()) {
            setError(error, i18n::text("packmeta.file.missing_file_name").arg(label));
            return false;
        }
        QString safeName;
        if (!ftbFileName(rawName, label, &safeName, error)) return false;
        const QString target = norm.isEmpty() ? safeName : norm + QLatin1Char('/') + safeName;
        if (!validateFtbTarget(target, label, error)) return false;
        *path = target;
        return true;
    }

    if (rawName.isEmpty()) {
        // 旧 full path：path 已含完整文件名。
        if (!validateFtbTarget(norm, label, error)) return false;
        *path = norm;
        return true;
    }

    QString safeName;
    if (!ftbFileName(rawName, label, &safeName, error)) return false;
    const QString last = norm.section(QLatin1Char('/'), -1);
    if (norm == safeName || last == safeName) {
        // 旧 full path：path 与 name 指向同一完整路径（如 "mods/a.jar" + "a.jar"）。
        if (!validateFtbTarget(norm, label, error)) return false;
        *path = norm;
        return true;
    }
    if (last.contains(QLatin1Char('.'))) {
        // 旧 full path：path 已含带扩展名的文件名，name 只作显示名。
        if (!validateFtbTarget(norm, label, error)) return false;
        *path = norm;
        return true;
    }
    // 现代 FTB App 写法：path 是目录，name 是文件名。
    const QString target = norm + QLatin1Char('/') + safeName;
    if (!validateFtbTarget(target, label, error)) return false;
    *path = target;
    return true;
}

void appendFtbUrls(const QJsonValue &value, QStringList *urls)
{
    auto add = [&](const QJsonValue &item) {
        QString text;
        if (item.isString()) {
            text = item.toString().trimmed();
        } else if (item.isObject()) {
            text = item.toObject().value(QStringLiteral("url")).toString().trimmed();
        }
        if (!text.isEmpty() && validHttpsUrl(text) && !urls->contains(text)) urls->append(text);
    };
    if (value.isArray()) {
        for (const QJsonValue &item : value.toArray()) add(item);
    } else if (!value.isUndefined() && !value.isNull()) {
        add(value);
    }
}

// 读取 FTB App 实例根 instance.json 的显示名称；帐号与启动参数等内部信息一概不导入。
bool readFtbInstanceName(const SourceDir &c, QString *name, Manifest *manifest, QString *error)
{
    bool present = false;
    if (!probeBase(c, QStringLiteral("instance.json"), &present, error)) return false;
    if (!present) return true;
    QJsonObject obj;
    if (!loadJsonObject(c.abs(QStringLiteral("instance.json")), c.rel(QStringLiteral("instance.json")), &obj, nullptr)) {
        manifest->warnings.append(i18n::text("packmeta.ftb.instance_json_invalid"));
        return true;
    }
    const QString raw = obj.value(QStringLiteral("name")).toString().trimmed();
    if (!raw.isEmpty() && !hasControl(raw)) *name = raw;
    return true;
}

// 目录里已有实际文件时，仅当大小与清单声明的校验值全部相符才复用；
// 清单没有提供任何校验信息时按路径复用。
bool ftbLocalFileMatches(const QString &abs, const File &remote)
{
    const QFileInfo info(abs);
    if (!info.isFile() || info.isSymLink()) return false;
    if (remote.size >= 0 && info.size() != remote.size) return false;
    const bool needSha1 = !remote.sha1.isEmpty();
    const bool needSha256 = !remote.sha256.isEmpty();
    const bool needSha512 = !remote.sha512.isEmpty();
    if (!needSha1 && !needSha256 && !needSha512) return true;
    QFile file(abs);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash h1(QCryptographicHash::Sha1);
    QCryptographicHash h256(QCryptographicHash::Sha256);
    QCryptographicHash h512(QCryptographicHash::Sha512);
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(1 << 16);
        if (chunk.isEmpty()) break;
        if (needSha1) h1.addData(chunk);
        if (needSha256) h256.addData(chunk);
        if (needSha512) h512.addData(chunk);
    }
    if (needSha1 && QString::fromLatin1(h1.result().toHex()) != remote.sha1) return false;
    if (needSha256 && QString::fromLatin1(h256.result().toHex()) != remote.sha256) return false;
    if (needSha512 && QString::fromLatin1(h512.result().toHex()) != remote.sha512) return false;
    return true;
}

// 扫描 FTB App 工作区/实例目录里已存在的实际游戏文件（mods、config、saves 等），
// 跳过 .ftbapp、instance.json、帐号文件和内部启动脚本；顶层点号前缀条目一律不导入。
bool collectFtbActualLocal(const SourceDir &c, QMap<QString, File> *actualMap, QString *error)
{
    static const QSet<QString> skipDirs = {
        QStringLiteral("overrides"), QStringLiteral("client-overrides"), QStringLiteral("logs"),
        QStringLiteral("crash-reports"), QStringLiteral("libraries"), QStringLiteral("versions"),
        QStringLiteral("assets"), QStringLiteral("natives"), QStringLiteral("downloads"),
        QStringLiteral("jre"), QStringLiteral("runtime"),
    };
    static const QSet<QString> skipFiles = {
        QStringLiteral("manifest.json"), QStringLiteral("ftb-manifest.json"), QStringLiteral("modpack.json"),
        QStringLiteral("pack.json"), QStringLiteral("version.json"), QStringLiteral("instance.json"),
        QStringLiteral("instance.json.bak"), QStringLiteral("instance.json__tmp"), QStringLiteral("modifications.json"),
        QStringLiteral("version_mods.json"), QStringLiteral("accounts.json"), QStringLiteral("launcher_accounts.json"),
        QStringLiteral("launcher_profiles.json"), QStringLiteral("launcher_profiles_microsoft_store.json"),
        QStringLiteral("usercache.json"), QStringLiteral("usernamecache.json"),
        QStringLiteral("authlib-injector.log"), QStringLiteral("launcher.log"), QStringLiteral("latest.log"),
    };
    static const QStringList skipScriptSuffixes = {
        QStringLiteral("sh"), QStringLiteral("bat"), QStringLiteral("cmd"), QStringLiteral("ps1"),
        QStringLiteral("psm1"), QStringLiteral("vbs"), QStringLiteral("command"), QStringLiteral("desktop"),
    };
    const QFileInfoList entries = QDir(c.baseAbs).entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
        QDir::Name | QDir::DirsFirst);
    for (const QFileInfo &entry : entries) {
        const QString name = entry.fileName();
        const QString lower = name.toLower();
        if (name.startsWith(QLatin1Char('.'))) continue; // .ftbapp、.git、.DS_Store 等点号前缀条目不导入
        if (lower == QStringLiteral("__macosx")) continue;
        if (entry.isSymLink()) {
            setError(error, i18n::text("packmeta.files.unsupported_link").arg(c.rel(name)));
            return false;
        }
        if (entry.isDir()) {
            if (skipDirs.contains(lower)) continue;
            if (!safePath(name)) {
                setError(error, i18n::text("packmeta.files.unsafe_path").arg(c.rel(name)));
                return false;
            }
            if (!usableTarget(name)) continue;
            QList<LocalEntry> items;
            if (!scanDirTree(c, name, QString(), &items, error, name)) return false;
            for (const LocalEntry &item : items) {
                const QString key = normKey(item.target);
                if (actualMap->contains(key)) {
                    setError(error, i18n::text("packmeta.files.duplicate_path").arg(item.target));
                    return false;
                }
                File file;
                file.path = item.target;
                file.source = item.source;
                file.title = fileStem(item.target);
                actualMap->insert(key, file);
            }
            continue;
        }
        if (!entry.isFile()) {
            setError(error, i18n::text("packmeta.files.unsupported_type").arg(c.rel(name)));
            return false;
        }
        if (skipFiles.contains(lower) || lower.endsWith(QStringLiteral(".log"))) continue;
        bool isScript = false;
        for (const QString &suffix : skipScriptSuffixes) {
            if (lower.endsWith(QLatin1Char('.') + suffix)) {
                isScript = true;
                break;
            }
        }
        if (isScript) continue; // 内部启动脚本不导入
        if (!safePath(name)) {
            setError(error, i18n::text("packmeta.files.unsafe_path").arg(c.rel(name)));
            return false;
        }
        if (!usableTarget(name)) continue;
        File file;
        file.path = name;
        file.source = c.basePrefix + name;
        file.title = name;
        actualMap->insert(normKey(name), file);
    }
    return true;
}

bool parseFtb(const QJsonObject &obj, const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("FTB App");

    // FTB App 的版本清单通常只有版本名（如 "1.0.0"）而没有整合包名；此时用目录名当整合包名。
    const QString rawName = obj.value(QStringLiteral("packName")).toString().trimmed().isEmpty()
        ? obj.value(QStringLiteral("name")).toString().trimmed()
        : obj.value(QStringLiteral("packName")).toString().trimmed();
    const QString title = obj.value(QStringLiteral("title")).toString().trimmed();
    QString versionField = obj.value(QStringLiteral("version")).toString().trimmed();
    if (versionField.isEmpty()) versionField = obj.value(QStringLiteral("versionId")).toString().trimmed();
    if (versionField.isEmpty()) versionField = obj.value(QStringLiteral("packVersion")).toString().trimmed();
    static const QRegularExpression versionLike(QStringLiteral("^[vV]?[0-9][0-9A-Za-z._+-]{0,40}$"));
    QString instanceName;
    if (!readFtbInstanceName(c, &instanceName, manifest, error)) return false;
    QString name;
    QString version;
    if (!instanceName.isEmpty()) {
        // FTB App 实例根 instance.json 的显示名称优先。
        name = instanceName;
        version = versionField.isEmpty() ? rawName : versionField;
    } else if (!title.isEmpty()) {
        name = title;
        version = versionField.isEmpty() ? rawName : versionField;
    } else if (!rawName.isEmpty() && versionLike.match(rawName).hasMatch()) {
        name = c.fallbackName;
        version = versionField.isEmpty() ? rawName : versionField;
    } else {
        name = rawName;
        version = versionField;
    }
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;
    if (!textField(version, i18n::text("packmeta.label.pack_version"), &manifest->version, error)) return false;
    if (obj.value(QStringLiteral("description")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("description")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    } else if (obj.value(QStringLiteral("summary")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("summary")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    }
    manifest->icon = cleanIcon(obj.value(QStringLiteral("icon")).toString());

    // targets
    const QJsonValue targetsValue = obj.value(QStringLiteral("targets"));
    if (!targetsValue.isArray()) {
        setError(error, i18n::text("packmeta.ftb.missing_targets"));
        return false;
    }
    QString minecraft;
    QList<QPair<QString, QString>> loaders;
    bool optifineSeen = false;
    for (const QJsonValue &value : targetsValue.toArray()) {
        if (!value.isObject()) {
            setError(error, i18n::text("packmeta.ftb.invalid_target_entry"));
            return false;
        }
        const QJsonObject target = value.toObject();
        const QString type = target.value(QStringLiteral("type")).toString().trimmed().toLower();
        const QString targetName = target.value(QStringLiteral("name")).toString().trimmed();
        const QString targetVersion = target.value(QStringLiteral("version")).toString().trimmed();
        if (type == QStringLiteral("game")) {
            if (!minecraft.isEmpty()) {
                setError(error, i18n::text("packmeta.ftb.multiple_game_targets"));
                return false;
            }
            minecraft = targetVersion.isEmpty() ? targetName : targetVersion;
        } else if (type == QStringLiteral("modloader")) {
            const QString lower = targetName.toLower();
            if (lower.contains(QStringLiteral("optifine"))) {
                optifineSeen = true;
                manifest->warnings.append(i18n::text("packmeta.warning.optifine"));
                continue;
            }
            const QString key = loaderKeyFromName(targetName);
            if (key.isEmpty() || key == QStringLiteral("none")) {
                setError(error, i18n::text("packmeta.ftb.unsupported_loader").arg(targetName));
                return false;
            }
            loaders.append({key, targetVersion});
        } else if (!type.isEmpty()) {
            manifest->warnings.append(i18n::text("packmeta.ftb.unknown_target_ignored").arg(type));
        }
    }
    if (minecraft.isEmpty()) {
        setError(error, i18n::text("packmeta.ftb.missing_game_version"));
        return false;
    }
    if (!setMinecraftField(manifest, minecraft, i18n::text("packmeta.label.format_ftb"), error)) return false;
    if (loaders.size() > 1) {
        QStringList names;
        for (const auto &loader : std::as_const(loaders)) names << loaderDisplayName(loader.first);
        setError(error, i18n::text("packmeta.ftb.multiple_loaders").arg(names.join(i18n::text("packmeta.common.list_separator"))));
        return false;
    }
    if (loaders.isEmpty()) {
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
    } else if (!setLoaderField(manifest, loaders.first().first, loaders.first().second,
                               i18n::text("packmeta.label.format_ftb"), error)) {
        return false;
    }
    Q_UNUSED(optifineSeen);

    // 覆盖目录（若归档自带）：overrides < client-overrides。覆盖目录里的文件始终作为本地内容。
    QMap<QString, File> localMap;
    if (!collectOverrideDir(c, QStringLiteral("overrides"), QString(), false, &localMap, error)) return false;
    if (!collectOverrideDir(c, QStringLiteral("client-overrides"), QString(), true, &localMap, error)) return false;

    // FTB App 工作区/实例目录里已解出的实际游戏文件（mods、config、saves 等）。
    // 与清单校验一致的文件复用为本地条目；清单未列出的存档、附加配置等也保留为本地条目。
    QMap<QString, File> actualMap;
    if (!collectFtbActualLocal(c, &actualMap, error)) return false;
    for (auto it = localMap.cbegin(); it != localMap.cend(); ++it) actualMap.remove(it.key());
    QSet<QString> serverOnlyKeys;

    const QJsonValue filesValue = obj.value(QStringLiteral("files"));
    if (!filesValue.isArray()) {
        setError(error, i18n::text("packmeta.ftb.missing_files"));
        return false;
    }
    QMap<QString, File> remoteMap;
    QList<File> emptyRemote;
    const QJsonArray files = filesValue.toArray();
    for (int i = 0; i < files.size(); ++i) {
        if (!files.at(i).isObject()) {
            setError(error, i18n::text("packmeta.ftb.invalid_file_entry").arg(i + 1));
            return false;
        }
        const QJsonObject entry = files.at(i).toObject();
        const QString label = i18n::text("packmeta.label.ftb_file").arg(i + 1);
        if (entry.value(QStringLiteral("serveronly")).toBool(false)) {
            // 仅服务端文件：仍校验路径边界，但不导入；实际目录里同路径的文件也不当本地内容导入。
            QString skippedPath;
            if (!resolveFtbEntryPath(entry, label, &skippedPath, error)) return false;
            serverOnlyKeys.insert(normKey(skippedPath));
            continue;
        }
        QString path;
        if (!resolveFtbEntryPath(entry, label, &path, error)) return false;
        const QString fullLabel = i18n::text("packmeta.common.name_with_detail").arg(label, path);

        File file;
        file.path = path;
        file.platform = QStringLiteral("ftb");
        bool optional = entry.value(QStringLiteral("optional")).toBool(false);
        file.required = !optional;
        if (entry.contains(QStringLiteral("required")) && entry.value(QStringLiteral("required")).isBool())
            file.required = entry.value(QStringLiteral("required")).toBool(true) && !optional;
        file.urls = collectUrls(entry);
        appendFtbUrls(entry.value(QStringLiteral("mirror")), &file.urls);
        appendFtbUrls(entry.value(QStringLiteral("mirrors")), &file.urls);
        if (!parseHashes(entry, fullLabel, &file, error)) return false;
        if (!parseSize(entry, fullLabel, &file.size, error)) return false;

        // FTB 的 CurseForge 关联 ID：只有存在时才作为 CurseForge 来源回退。
        const QJsonValue curseValue = entry.value(QStringLiteral("curseforge"));
        if (curseValue.isObject()) {
            const QJsonObject curse = curseValue.toObject();
            qint64 projectId = 0, fileId = 0;
            if (firstPositiveId(curse, {QStringLiteral("project"), QStringLiteral("projectId"), QStringLiteral("projectID")}, &projectId))
                file.projectId = QString::number(projectId);
            if (firstPositiveId(curse, {QStringLiteral("file"), QStringLiteral("fileId"), QStringLiteral("fileID")}, &fileId))
                file.versionId = QString::number(fileId);
        }

        const QString titleValue = entry.value(QStringLiteral("title")).toString().trimmed();
        const QString nameValue = entry.value(QStringLiteral("name")).toString().trimmed();
        const QString display = !titleValue.isEmpty() ? titleValue : nameValue;
        file.title = (!display.isEmpty() && !hasControl(display)) ? display : fileStem(path);

        const QString key = normKey(file.path);
        if (localMap.contains(key)) continue; // 本地覆盖优先
        auto actualIt = actualMap.find(key);
        if (actualIt != actualMap.end()) {
            if (ftbLocalFileMatches(c.abs(file.path), file)) {
                // 实际目录里已有与清单校验一致的文件：复用为本地条目，不再下载。
                File local = actualIt.value();
                local.required = file.required;
                local.title = file.title;
                localMap.insert(key, local);
                actualMap.erase(actualIt);
                continue;
            }
            actualMap.erase(actualIt); // 与清单不一致，按清单重新获取
            manifest->warnings.append(i18n::text("packmeta.ftb.local_file_mismatch").arg(file.path));
        }
        if (!appendRemote(file, &remoteMap, &emptyRemote, error)) return false;
    }
    // 清单之外、实际目录里已存在的游戏文件（存档、附加配置等）作为本地条目保留，用户可取消勾选。
    for (auto it = actualMap.cbegin(); it != actualMap.cend(); ++it) {
        if (localMap.contains(it.key()) || remoteMap.contains(it.key()) || serverOnlyKeys.contains(it.key())) continue;
        localMap.insert(it.key(), it.value());
    }
    return finishFiles(manifest, localMap, remoteMap, emptyRemote, error);
}

// ---------------- MCBBS ----------------

bool mcbbsSettings(const QJsonObject &obj, bool *installMods, bool *installResourcepack)
{
    *installMods = true;
    *installResourcepack = true;
    bool found = false;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject settings = it.value().toObject();
        if (!settings.contains(QStringLiteral("install_mods"))
            && !settings.contains(QStringLiteral("install_resourcepack")))
            continue;
        found = true;
        if (settings.contains(QStringLiteral("install_mods")))
            *installMods = settings.value(QStringLiteral("install_mods")).toBool(true);
        if (settings.contains(QStringLiteral("install_resourcepack")))
            *installResourcepack = settings.value(QStringLiteral("install_resourcepack")).toBool(true);
        break;
    }
    return found;
}

bool parseMcbbs(const QJsonObject &obj, const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("MCBBS");

    QString name = obj.value(QStringLiteral("name")).toString();
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;
    if (!textField(obj.value(QStringLiteral("version")).toString(), i18n::text("packmeta.label.pack_version"), &manifest->version, error))
        return false;
    if (obj.value(QStringLiteral("description")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("description")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    }
    manifest->icon = cleanIcon(obj.value(QStringLiteral("icon")).toString());

    const QJsonValue addonsValue = obj.value(QStringLiteral("addons"));
    if (!addonsValue.isArray()) {
        setError(error, i18n::text("packmeta.mcbbs.missing_addons"));
        return false;
    }
    QString minecraft;
    QString loaderKey;
    QString loaderVersion;
    bool optifineSeen = false;
    for (const QJsonValue &value : addonsValue.toArray()) {
        if (!value.isObject()) {
            setError(error, i18n::text("packmeta.mcbbs.invalid_addon_entry"));
            return false;
        }
        const QJsonObject addon = value.toObject();
        const QString id = addon.value(QStringLiteral("id")).toString().trimmed().toLower();
        const QString version = addon.value(QStringLiteral("version")).toString().trimmed();
        if (id.isEmpty()) {
            setError(error, i18n::text("packmeta.mcbbs.addon_missing_id"));
            return false;
        }
        if (id == QStringLiteral("game") || id == QStringLiteral("minecraft")) {
            if (!minecraft.isEmpty()) {
                setError(error, i18n::text("packmeta.mcbbs.duplicate_game_version"));
                return false;
            }
            minecraft = version;
            continue;
        }
        if (id.contains(QStringLiteral("optifine"))) {
            optifineSeen = true;
            manifest->warnings.append(i18n::text("packmeta.warning.optifine"));
            continue;
        }
        const QString key = loaderKeyFromName(id);
        if (key.isEmpty() || key == QStringLiteral("none")) {
            manifest->warnings.append(i18n::text("packmeta.mcbbs.unknown_component_ignored").arg(id));
            continue;
        }
        if (!loaderKey.isEmpty()) {
            setError(error, i18n::text("packmeta.mcbbs.multiple_loaders"));
            return false;
        }
        loaderKey = key;
        loaderVersion = version;
    }
    if (minecraft.isEmpty()) {
        setError(error, i18n::text("packmeta.mcbbs.missing_game_version"));
        return false;
    }
    if (!setMinecraftField(manifest, minecraft, i18n::text("packmeta.label.format_mcbbs"), error)) return false;
    if (loaderKey.isEmpty()) {
        manifest->loader = QStringLiteral("none");
        manifest->loaderVersion.clear();
    } else if (!setLoaderField(manifest, loaderKey, loaderVersion, i18n::text("packmeta.label.format_mcbbs"), error)) {
        return false;
    }
    Q_UNUSED(optifineSeen);

    bool installMods = true, installResourcepack = true;
    mcbbsSettings(obj, &installMods, &installResourcepack);

    // 未支持的自定义库与启动参数只提示，不导入。
    const QJsonValue librariesValue = obj.value(QStringLiteral("libraries"));
    if (librariesValue.isArray() && !librariesValue.toArray().isEmpty())
        manifest->warnings.append(i18n::text("packmeta.mcbbs.libraries_ignored")
                                      .arg(librariesValue.toArray().size()));
    const QJsonValue launchValue = obj.value(QStringLiteral("launchInfo"));
    if (launchValue.isObject()) {
        const QJsonObject launch = launchValue.toObject();
        const bool hasArgs = (launch.value(QStringLiteral("launchArgument")).isArray()
                              && !launch.value(QStringLiteral("launchArgument")).toArray().isEmpty())
            || (launch.value(QStringLiteral("javaArgument")).isArray()
                && !launch.value(QStringLiteral("javaArgument")).toArray().isEmpty());
        if (hasArgs)
            manifest->warnings.append(i18n::text("packmeta.mcbbs.launch_args_ignored"));
    }

    const QString fileApiRaw = obj.value(QStringLiteral("fileApi")).toString().trimmed();
    QString fileApi = fileApiRaw;
    while (fileApi.endsWith(QLatin1Char('/'))) fileApi.chop(1);

    // 本地覆盖目录 overrides/
    QMap<QString, File> localMap;
    if (!collectOverrideDir(c, QStringLiteral("overrides"), QString(), false, &localMap, error)) return false;

    const QJsonValue filesValue = obj.value(QStringLiteral("files"));
    if (!filesValue.isArray()) {
        setError(error, i18n::text("packmeta.mcbbs.missing_files"));
        return false;
    }
    QMap<QString, File> remoteMap;
    QList<File> emptyRemote;
    const QJsonArray files = filesValue.toArray();
    for (int i = 0; i < files.size(); ++i) {
        if (!files.at(i).isObject()) {
            setError(error, i18n::text("packmeta.mcbbs.invalid_file_entry").arg(i + 1));
            return false;
        }
        const QJsonObject entry = files.at(i).toObject();
        const QString label = i18n::text("packmeta.label.mcbbs_file").arg(i + 1);
        const bool curseLike = entry.contains(QStringLiteral("projectID")) || entry.contains(QStringLiteral("projectId"))
            || entry.contains(QStringLiteral("fileID")) || entry.contains(QStringLiteral("fileId"));
        const bool addonLike = entry.contains(QStringLiteral("path")) || entry.contains(QStringLiteral("hash"));
        if (curseLike) {
            qint64 projectId = 0, fileId = 0;
            if (!firstPositiveId(entry, {QStringLiteral("projectID"), QStringLiteral("projectId"), QStringLiteral("project_id")}, &projectId)
                || !firstPositiveId(entry, {QStringLiteral("fileID"), QStringLiteral("fileId"), QStringLiteral("file_id")}, &fileId)) {
                setError(error, i18n::text("packmeta.file.missing_project_file_id").arg(label));
                return false;
            }
            File file;
            file.platform = QStringLiteral("curseforge");
            file.projectId = QString::number(projectId);
            file.versionId = QString::number(fileId);
            file.required = installMods;
            const QString fileNameRaw = entry.value(QStringLiteral("fileName")).toString().trimmed();
            if (!fileNameRaw.isEmpty()) {
                QString fileName;
                if (!singleFileName(fileNameRaw, label, &fileName, error)) return false;
                file.path = QStringLiteral("mods/") + fileName;
                file.title = fileName;
            }
            const QString url = entry.value(QStringLiteral("url")).toString().trimmed();
            if (validHttpsUrl(url)) file.urls.append(url);
            if (!file.path.isEmpty()) {
                const QString key = normKey(file.path);
                if (localMap.contains(key)) continue; // 本地覆盖优先
                if (!appendRemote(file, &remoteMap, &emptyRemote, error)) return false;
            } else {
                emptyRemote.append(file);
            }
        } else if (addonLike) {
            QString path = entry.value(QStringLiteral("path")).toString().trimmed();
            if (path.isEmpty()) {
                setError(error, i18n::text("packmeta.file.missing_path").arg(label));
                return false;
            }
            if (!safePath(path)) {
                setError(error, i18n::text("packmeta.file.unsafe_path").arg(label, path));
                return false;
            }
            if (!usableTarget(path)) {
                setError(error, i18n::text("packmeta.file.reserved_path").arg(label, path));
                return false;
            }
            const QString fullLabel = i18n::text("packmeta.common.name_with_detail").arg(label, path);
            const QString key = normKey(path);
            if (localMap.contains(key)) continue; // 本地覆盖优先
            const QString hash = entry.value(QStringLiteral("hash")).toString().trimmed();
            if (!hash.isEmpty() && !validHex(hash, 40)) {
                setError(error, i18n::text("packmeta.file.invalid_sha1").arg(fullLabel));
                return false;
            }
            const QString url = fileApi + QStringLiteral("/overrides/") + path;
            if (fileApi.isEmpty() || !validHttpsUrl(url)) {
                setError(error, i18n::text("packmeta.mcbbs.missing_file_api").arg(fullLabel));
                return false;
            }
            File file;
            file.platform = QStringLiteral("direct");
            file.path = path;
            file.urls.append(url);
            if (!hash.isEmpty()) file.sha1 = hash.toLower();
            file.required = path.startsWith(QStringLiteral("mods/")) ? installMods
                : path.startsWith(QStringLiteral("resourcepacks/")) ? installResourcepack
                : true;
            file.title = fileStem(path);
            if (!appendRemote(file, &remoteMap, &emptyRemote, error)) return false;
        } else {
            setError(error, i18n::text("packmeta.mcbbs.unknown_file_entry").arg(label));
            return false;
        }
    }
    return finishFiles(manifest, localMap, remoteMap, emptyRemote, error);
}

// ---------------- 通用 manifest.json ----------------

bool parseGenericManifest(const QJsonObject &obj, const SourceDir &c, Manifest *manifest, QString *error)
{
    manifest->format = QStringLiteral("Manifest");

    QString name = obj.value(QStringLiteral("name")).toString();
    if (name.trimmed().isEmpty()) name = obj.value(QStringLiteral("title")).toString();
    if (!textField(name, i18n::text("packmeta.label.pack_name"), &manifest->name, error)) return false;
    if (manifest->name.isEmpty()) manifest->name = c.fallbackName;
    QString version = obj.value(QStringLiteral("version")).toString();
    if (version.trimmed().isEmpty()) version = obj.value(QStringLiteral("versionId")).toString();
    if (version.trimmed().isEmpty()) version = obj.value(QStringLiteral("packVersion")).toString();
    if (!textField(version, i18n::text("packmeta.label.pack_version"), &manifest->version, error)) return false;
    if (obj.value(QStringLiteral("description")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("description")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    } else if (obj.value(QStringLiteral("summary")).isString()) {
        if (!descriptionField(obj.value(QStringLiteral("summary")).toString(), i18n::text("packmeta.label.pack_description"),
                              &manifest->description, error))
            return false;
    }
    manifest->icon = cleanIcon(obj.value(QStringLiteral("icon")).toString());

    // 游戏版本
    QString minecraft;
    const QJsonValue mcValue = obj.value(QStringLiteral("minecraft"));
    if (mcValue.isObject()) minecraft = mcValue.toObject().value(QStringLiteral("version")).toString();
    else if (mcValue.isString()) minecraft = mcValue.toString();
    if (minecraft.trimmed().isEmpty()) minecraft = obj.value(QStringLiteral("gameVersion")).toString();
    if (minecraft.trimmed().isEmpty()) minecraft = obj.value(QStringLiteral("minecraftVersion")).toString();
    if (minecraft.trimmed().isEmpty()) minecraft = obj.value(QStringLiteral("mcVersion")).toString();
    if (minecraft.trimmed().isEmpty()) {
        setError(error, i18n::text("packmeta.manifest.missing_game_version"));
        return false;
    }
    if (!setMinecraftField(manifest, minecraft, i18n::text("packmeta.label.format_manifest"), error)) return false;

    // 加载器
    QString loaderRaw = obj.value(QStringLiteral("loader")).toString();
    if (loaderRaw.trimmed().isEmpty()) loaderRaw = obj.value(QStringLiteral("modLoader")).toString();
    QString loaderVersion = obj.value(QStringLiteral("loaderVersion")).toString();
    if (loaderVersion.trimmed().isEmpty()) loaderVersion = obj.value(QStringLiteral("modLoaderVersion")).toString();
    QString loaderKey;
    if (!loaderRaw.trimmed().isEmpty()) {
        loaderKey = loaderKeyFromName(loaderRaw);
        if (loaderKey.isEmpty()) {
            setError(error, i18n::text("packmeta.manifest.unsupported_loader").arg(loaderRaw));
            return false;
        }
    } else {
        QList<QPair<QString, QString>> found;
        for (const QString &field : {QStringLiteral("forge"), QStringLiteral("neoforge"), QStringLiteral("fabric"),
                                     QStringLiteral("quilt"), QStringLiteral("liteloader"), QStringLiteral("legacyfabric")}) {
            const QJsonValue value = obj.value(field);
            if (value.isString() && !value.toString().trimmed().isEmpty()) found.append({field, value.toString()});
        }
        if (found.size() > 1) {
            setError(error, i18n::text("packmeta.manifest.multiple_loaders"));
            return false;
        }
        if (found.size() == 1) {
            loaderKey = found.first().first;
            loaderVersion = found.first().second;
        } else {
            loaderKey = QStringLiteral("none");
        }
    }
    if (!setLoaderField(manifest, loaderKey, loaderVersion, i18n::text("packmeta.label.format_manifest"), error)) return false;

    // 覆盖目录
    QString overridesDir = QStringLiteral("overrides");
    const QJsonValue overridesValue = obj.value(QStringLiteral("overrides"));
    if (overridesValue.isString()) {
        QString raw = overridesValue.toString().trimmed();
        while (raw.endsWith(QLatin1Char('/'))) raw.chop(1);
        if (!raw.isEmpty()) {
            if (!safePath(raw)) {
                setError(error, i18n::text("packmeta.manifest.unsafe_overrides").arg(overridesValue.toString()));
                return false;
            }
            overridesDir = raw;
        }
    }
    QMap<QString, File> localMap;
    if (!collectOverrideDir(c, overridesDir, QString(), false, &localMap, error)) return false;
    if (overridesDir != QStringLiteral("client-overrides")
        && !collectOverrideDir(c, QStringLiteral("client-overrides"), QString(), true, &localMap, error))
        return false;

    const QJsonValue filesValue = obj.value(QStringLiteral("files"));
    if (!filesValue.isArray()) {
        setError(error, i18n::text("packmeta.manifest.missing_files"));
        return false;
    }
    QMap<QString, File> remoteMap;
    QList<File> emptyRemote;
    const QJsonArray files = filesValue.toArray();
    for (int i = 0; i < files.size(); ++i) {
        if (!files.at(i).isObject()) {
            setError(error, i18n::text("packmeta.manifest.invalid_file_entry").arg(i + 1));
            return false;
        }
        const QJsonObject entry = files.at(i).toObject();
        const QString label = i18n::text("packmeta.label.manifest_file").arg(i + 1);
        QString path = entry.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty()) {
            const QString fileName = entry.value(QStringLiteral("fileName")).toString().trimmed();
            if (!fileName.isEmpty()) {
                QString safeName;
                if (!singleFileName(fileName, label, &safeName, error)) return false;
                path = QStringLiteral("mods/") + safeName;
            }
        }
        if (path.isEmpty()) {
            setError(error, i18n::text("packmeta.file.missing_path").arg(label));
            return false;
        }
        if (!safePath(path)) {
            setError(error, i18n::text("packmeta.file.unsafe_path").arg(label, path));
            return false;
        }
        if (!usableTarget(path)) {
            setError(error, i18n::text("packmeta.file.reserved_path").arg(label, path));
            return false;
        }
        const QString fullLabel = i18n::text("packmeta.common.name_with_detail").arg(label, path);

        File file;
        file.path = path;
        file.required = entry.value(QStringLiteral("required")).toBool(true);
        if (entry.value(QStringLiteral("optional")).toBool(false)) file.required = false;

        const QString platformRaw = entry.value(QStringLiteral("platform")).toString().trimmed().toLower();
        if (!platformRaw.isEmpty()) {
            if (platformRaw != QStringLiteral("modrinth") && platformRaw != QStringLiteral("curseforge")
                && platformRaw != QStringLiteral("ftb") && platformRaw != QStringLiteral("direct")) {
                setError(error, i18n::text("packmeta.file.unsupported_platform").arg(fullLabel, platformRaw));
                return false;
            }
            file.platform = platformRaw;
            auto idString = [&](const QStringList &keys) -> QString {
                for (const QString &key : keys) {
                    if (!entry.contains(key)) continue;
                    const QJsonValue value = entry.value(key);
                    if (value.isString()) return value.toString().trimmed();
                    if (value.isDouble()) {
                        qint64 id = 0;
                        if (parsePositiveId(value, &id)) return QString::number(id);
                    }
                }
                return QString();
            };
            file.projectId = idString({QStringLiteral("projectId"), QStringLiteral("projectID"), QStringLiteral("project")});
            file.versionId = idString({QStringLiteral("versionId"), QStringLiteral("versionID"), QStringLiteral("fileId"), QStringLiteral("fileID")});
            if ((file.platform == QStringLiteral("modrinth") || file.platform == QStringLiteral("curseforge"))
                && (file.projectId.isEmpty() || file.versionId.isEmpty())) {
                setError(error, i18n::text("packmeta.file.missing_source_id").arg(fullLabel));
                return false;
            }
        } else {
            file.platform = QStringLiteral("direct");
        }
        file.urls = collectUrls(entry);
        if (file.platform == QStringLiteral("direct") && file.urls.isEmpty()) {
            setError(error, i18n::text("packmeta.file.missing_https_url").arg(fullLabel));
            return false;
        }
        if (!parseHashes(entry, fullLabel, &file, error)) return false;
        if (!parseSize(entry, fullLabel, &file.size, error)) return false;
        QString titleValue = entry.value(QStringLiteral("title")).toString().trimmed();
        if (titleValue.isEmpty()) titleValue = entry.value(QStringLiteral("name")).toString().trimmed();
        file.title = (!titleValue.isEmpty() && !hasControl(titleValue)) ? titleValue : fileStem(path);

        const QString key = normKey(file.path);
        if (localMap.contains(key)) continue; // 本地覆盖优先
        if (!appendRemote(file, &remoteMap, &emptyRemote, error)) return false;
    }
    return finishFiles(manifest, localMap, remoteMap, emptyRemote, error);
}

// ---------------- 格式识别 ----------------

enum class Kind { None, Lqj, MultiMc, Hmcl, Mcbbs, CurseForge, Modrinth, Ftb, Manifest };

bool classifyManifestJson(const QJsonObject &obj, Kind *kind)
{
    const QJsonValue filesValue = obj.value(QStringLiteral("files"));
    const QJsonArray files = filesValue.toArray();
    bool hasProject = false;
    bool hasDirect = false;
    bool hasPlatformKey = false;
    for (const QJsonValue &value : files) {
        if (!value.isObject()) continue;
        const QJsonObject entry = value.toObject();
        if (entry.contains(QStringLiteral("projectID")) || entry.contains(QStringLiteral("projectId"))
            || entry.contains(QStringLiteral("project_id")) || entry.contains(QStringLiteral("fileID"))
            || entry.contains(QStringLiteral("fileId")) || entry.contains(QStringLiteral("file_id")))
            hasProject = true;
        if (entry.contains(QStringLiteral("platform"))) hasPlatformKey = true;
        if (entry.contains(QStringLiteral("url")) || entry.contains(QStringLiteral("urls"))
            || entry.contains(QStringLiteral("downloads")) || entry.contains(QStringLiteral("path")))
            hasDirect = true;
    }
    bool hasSettings = false;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject nested = it.value().toObject();
        if (nested.contains(QStringLiteral("install_mods")) || nested.contains(QStringLiteral("install_resourcepack"))) {
            hasSettings = true;
            break;
        }
    }
    const bool hasTargets = obj.value(QStringLiteral("targets")).isArray();
    const bool mcbbsMarker = obj.contains(QStringLiteral("addons")) || obj.contains(QStringLiteral("fileApi"))
        || obj.contains(QStringLiteral("launchInfo")) || obj.contains(QStringLiteral("forceUpdate"))
        || obj.contains(QStringLiteral("origins")) || hasSettings;
    if (mcbbsMarker && !hasTargets) {
        *kind = Kind::Mcbbs;
        return true;
    }
    if (hasTargets) {
        *kind = Kind::Ftb;
        return true;
    }
    const QString manifestType = obj.value(QStringLiteral("manifestType")).toString().trimmed();
    const bool hasMinecraftObject = obj.value(QStringLiteral("minecraft")).isObject();
    const bool hasModLoaders = hasMinecraftObject
        && obj.value(QStringLiteral("minecraft")).toObject().value(QStringLiteral("modLoaders")).isArray();
    if (manifestType == QStringLiteral("minecraftModpack") || hasModLoaders) {
        *kind = Kind::CurseForge;
        return true;
    }
    // 通用清单的线索：显式 platform、字符串形式游戏版本，或 loader 字段，或只有直链而无平台 ID。
    const bool hasMinecraftKind = obj.value(QStringLiteral("minecraft")).isString()
        || obj.contains(QStringLiteral("gameVersion")) || obj.contains(QStringLiteral("minecraftVersion"))
        || obj.contains(QStringLiteral("mcVersion")) || obj.contains(QStringLiteral("loader"))
        || obj.contains(QStringLiteral("modLoader"));
    if (hasPlatformKey || hasMinecraftKind || (hasDirect && !hasProject)) {
        *kind = Kind::Manifest;
        return true;
    }
    if (hasProject || hasMinecraftObject) {
        *kind = Kind::CurseForge;
        return true;
    }
    if (hasDirect) {
        *kind = Kind::Manifest;
        return true;
    }
    *kind = Kind::None;
    return false;
}

Kind detectInDir(const QString &dirAbs, QString *error, bool *failed)
{
    *failed = false;
    auto state = [&](const QString &rel, bool *present) -> bool {
        *present = false;
        const QStringList parts = rel.split(QLatin1Char('/'));
        QString built;
        for (int i = 0; i < parts.size(); ++i) {
            built = built.isEmpty() ? parts.at(i) : built + QLatin1Char('/') + parts.at(i);
            const QFileInfo info(dirAbs + QLatin1Char('/') + built);
            if (info.isSymLink()) {
                setError(error, i18n::text("packmeta.identify.manifest_symlink").arg(rel));
                *failed = true;
                return false;
            }
            if (i + 1 < parts.size()) {
                if (!info.exists() || !info.isDir()) return true; // 中间层缺失或不是目录：候选文件不存在
                continue;
            }
            *present = info.exists();
            if (info.exists() && !info.isFile()) {
                setError(error, i18n::text("packmeta.common.not_regular_file").arg(rel));
                *failed = true;
                return false;
            }
        }
        return true;
    };
    bool present = false;
    if (!state(QStringLiteral("game.txt"), &present)) return Kind::None;
    if (present) return Kind::Lqj;
    if (!state(QStringLiteral("modrinth.index.json"), &present)) return Kind::None;
    if (present) return Kind::Modrinth;
    if (!state(QStringLiteral("mcbbs.packmeta"), &present)) return Kind::None;
    if (present) return Kind::Mcbbs;
    if (!state(QStringLiteral("ftb-manifest.json"), &present)) return Kind::None;
    if (present) return Kind::Ftb;
    if (!state(QStringLiteral(".ftbapp/version.json"), &present)) return Kind::None;
    if (present) return Kind::Ftb;
    if (!state(QStringLiteral("manifest.json"), &present)) return Kind::None;
    if (present) {
        QJsonObject obj;
        if (!loadJsonObject(dirAbs + QStringLiteral("/manifest.json"), QStringLiteral("manifest.json"), &obj, error)) {
            *failed = true;
            return Kind::None;
        }
        Kind kind = Kind::None;
        if (!classifyManifestJson(obj, &kind)) {
            setError(error, i18n::text("packmeta.identify.unrecognized_manifest_json"));
            *failed = true;
            return Kind::None;
        }
        return kind;
    }
    // 直接 version.json：只有具备 FTB 版本清单特征时才识别；实例根的 __comment 标记文件忽略。
    {
        const QFileInfo versionInfo(dirAbs + QLatin1Char('/') + QStringLiteral("version.json"));
        if (versionInfo.isSymLink()) {
            setError(error, i18n::text("packmeta.identify.manifest_symlink_version"));
            *failed = true;
            return Kind::None;
        }
        if (versionInfo.isFile()) {
            QJsonObject obj;
            if (loadJsonObject(dirAbs + QLatin1Char('/') + QStringLiteral("version.json"), QStringLiteral("version.json"),
                               &obj, nullptr)
                && looksLikeFtbVersion(obj))
                return Kind::Ftb;
        }
    }
    if (!state(QStringLiteral("modpack.json"), &present)) return Kind::None;
    if (present) {
        QJsonObject obj;
        if (!loadJsonObject(dirAbs + QStringLiteral("/modpack.json"), QStringLiteral("modpack.json"), &obj, error)) {
            *failed = true;
            return Kind::None;
        }
        if (obj.value(QStringLiteral("targets")).isArray()) return Kind::Ftb;
        return Kind::Hmcl;
    }
    if (!state(QStringLiteral("minecraft/pack.json"), &present)) return Kind::None;
    if (present) return Kind::Hmcl;
    if (!state(QStringLiteral("pack.json"), &present)) return Kind::None;
    if (present) {
        QJsonObject obj;
        if (!loadJsonObject(dirAbs + QStringLiteral("/pack.json"), QStringLiteral("pack.json"), &obj, error)) {
            *failed = true;
            return Kind::None;
        }
        if (obj.value(QStringLiteral("targets")).isArray()) return Kind::Ftb;
        return Kind::Hmcl;
    }
    if (!state(QStringLiteral("mmc-pack.json"), &present)) return Kind::None;
    if (present) return Kind::MultiMc;
    if (!state(QStringLiteral("instance.cfg"), &present)) return Kind::None;
    if (present) return Kind::MultiMc;
    return Kind::None;
}

QString formatName(Kind kind)
{
    switch (kind) {
    case Kind::Lqj: return QStringLiteral("LQJ");
    case Kind::MultiMc: return QStringLiteral("MultiMC/Prism");
    case Kind::Hmcl: return QStringLiteral("HMCL");
    case Kind::Mcbbs: return QStringLiteral("MCBBS");
    case Kind::CurseForge: return QStringLiteral("CurseForge");
    case Kind::Modrinth: return QStringLiteral("Modrinth");
    case Kind::Ftb: return QStringLiteral("FTB App");
    case Kind::Manifest: return QStringLiteral("Manifest");
    default: return QString();
    }
}

} // namespace

namespace packs {

bool parse(const QString &root, Manifest *result, QString *error)
{
    if (error) error->clear();
    if (!result) {
        setError(error, i18n::text("packmeta.identify.missing_result"));
        return false;
    }
    *result = Manifest();
    if (root.trimmed().isEmpty()) {
        setError(error, i18n::text("packmeta.identify.choose_folder"));
        return false;
    }
    const QFileInfo rootInfo(root);
    if (rootInfo.isSymLink()) {
        setError(error, i18n::text("packmeta.identify.root_symlink"));
        return false;
    }
    if (!rootInfo.exists() || !rootInfo.isDir()) {
        setError(error, i18n::text("packmeta.identify.root_not_found"));
        return false;
    }
    const QString rootAbs = QDir::cleanPath(rootInfo.absoluteFilePath());
    QString detectError;
    bool failed = false;
    Kind kind = detectInDir(rootAbs, &detectError, &failed);
    if (failed) {
        setError(error, detectError);
        return false;
    }

    // 识别一层包装文件夹（例如 zip 里再套一个文件夹）。
    QString baseRel;
    if (kind == Kind::None) {
        QStringList foundNames;
        QList<Kind> foundKinds;
        QStringList errors;
        const QFileInfoList entries = QDir(rootAbs).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
        for (const QFileInfo &entry : entries) {
            const QString name = entry.fileName();
            if (name == QStringLiteral("__MACOSX") || name.startsWith(QLatin1Char('.'))) continue;
            if (entry.isSymLink()) continue;
            if (!entry.isDir()) continue;
            QString subError;
            bool subFailed = false;
            const Kind sub = detectInDir(entry.absoluteFilePath(), &subError, &subFailed);
            if (subFailed) {
                errors.append(subError);
                continue;
            }
            if (sub != Kind::None) {
                foundNames.append(name);
                foundKinds.append(sub);
            }
        }
        if (foundNames.size() == 1) {
            if (!safePath(foundNames.first())) {
                setError(error, i18n::text("packmeta.identify.unsafe_wrapper_name").arg(foundNames.first()));
                return false;
            }
            baseRel = foundNames.first();
            kind = foundKinds.first();
        } else if (foundNames.size() > 1) {
            setError(error, i18n::text("packmeta.identify.multiple_wrapper_dirs")
                                 .arg(foundNames.join(i18n::text("packmeta.common.list_separator"))));
            return false;
        } else if (errors.size() == 1) {
            setError(error, errors.first());
            return false;
        } else if (!errors.isEmpty()) {
            setError(error, i18n::text("packmeta.identify.invalid_manifests"));
            return false;
        } else {
            setError(error, i18n::text("packmeta.identify.no_supported_manifest"));
            return false;
        }
    }

    SourceDir c;
    c.rootAbs = rootAbs;
    c.baseRel = baseRel;
    c.baseAbs = baseRel.isEmpty() ? rootAbs : rootAbs + QLatin1Char('/') + baseRel;
    c.basePrefix = baseRel.isEmpty() ? QString() : baseRel + QLatin1Char('/');
    const QString dirName = QFileInfo(c.baseAbs).fileName();
    c.fallbackName = (!dirName.isEmpty() && !hasControl(dirName)) ? dirName : i18n::text("packmeta.name.fallback");

    Manifest manifest;
    bool ok = false;
    switch (kind) {
    case Kind::Lqj:
        ok = parseLqj(c, &manifest, error);
        break;
    case Kind::MultiMc:
        ok = parseMultiMc(c, &manifest, error);
        break;
    case Kind::Hmcl:
        ok = parseHmcl(c, &manifest, error);
        break;
    case Kind::Mcbbs: {
        QJsonObject obj;
        bool hasPackmeta = false;
        if (!probeBase(c, QStringLiteral("mcbbs.packmeta"), &hasPackmeta, error)) return false;
        const QString rel = hasPackmeta ? QStringLiteral("mcbbs.packmeta") : QStringLiteral("manifest.json");
        if (!loadJsonObject(c.abs(rel), c.rel(rel), &obj, error)) return false;
        ok = parseMcbbs(obj, c, &manifest, error);
        break;
    }
    case Kind::CurseForge: {
        QJsonObject obj;
        if (!loadJsonObject(c.abs(QStringLiteral("manifest.json")), c.rel(QStringLiteral("manifest.json")), &obj, error))
            return false;
        ok = parseCurseForge(obj, c, &manifest, error);
        break;
    }
    case Kind::Modrinth: {
        QJsonObject obj;
        if (!loadJsonObject(c.abs(QStringLiteral("modrinth.index.json")), c.rel(QStringLiteral("modrinth.index.json")),
                            &obj, error))
            return false;
        ok = parseModrinth(obj, c, &manifest, error);
        break;
    }
    case Kind::Ftb: {
        QJsonObject obj;
        QString rel;
        bool present = false;
        if (!probeBase(c, QStringLiteral("ftb-manifest.json"), &present, error)) return false;
        if (present) rel = QStringLiteral("ftb-manifest.json");
        if (rel.isEmpty()) {
            if (!probeBase(c, QStringLiteral(".ftbapp/version.json"), &present, error)) return false;
            if (present) rel = QStringLiteral(".ftbapp/version.json");
        }
        if (rel.isEmpty()) {
            if (!probeBase(c, QStringLiteral("manifest.json"), &present, error)) return false;
            if (present) rel = QStringLiteral("manifest.json");
        }
        if (rel.isEmpty()) {
            // 直接 version.json：只在具备 FTB 特征时识别（实例根的标记文件不算）。
            const QFileInfo versionInfo(c.abs(QStringLiteral("version.json")));
            if (versionInfo.isSymLink()) {
                setError(error, i18n::text("packmeta.identify.manifest_symlink").arg(c.rel(QStringLiteral("version.json"))));
                return false;
            }
            if (versionInfo.isFile()) {
                QJsonObject probe;
                if (loadJsonObject(c.abs(QStringLiteral("version.json")), c.rel(QStringLiteral("version.json")), &probe, nullptr)
                    && looksLikeFtbVersion(probe))
                    rel = QStringLiteral("version.json");
            }
        }
        if (rel.isEmpty()) {
            if (!probeBase(c, QStringLiteral("modpack.json"), &present, error)) return false;
            if (present) rel = QStringLiteral("modpack.json");
        }
        if (rel.isEmpty()) {
            if (!probeBase(c, QStringLiteral("pack.json"), &present, error)) return false;
            if (present) rel = QStringLiteral("pack.json");
        }
        if (rel.isEmpty()) {
            setError(error, i18n::text("packmeta.identify.unrecognized_ftb"));
            return false;
        }
        if (!loadJsonObject(c.abs(rel), c.rel(rel), &obj, error)) return false;
        ok = parseFtb(obj, c, &manifest, error);
        break;
    }
    case Kind::Manifest: {
        QJsonObject obj;
        if (!loadJsonObject(c.abs(QStringLiteral("manifest.json")), c.rel(QStringLiteral("manifest.json")), &obj, error))
            return false;
        ok = parseGenericManifest(obj, c, &manifest, error);
        break;
    }
    default:
        setError(error, i18n::text("packmeta.identify.unrecognized_format"));
        return false;
    }
    if (!ok) return false;
    manifest.format = formatName(kind);
    if (manifest.files.size() > kMaxFiles) {
        setError(error, i18n::text("packmeta.files.too_many"));
        return false;
    }
    *result = manifest;
    return true;
}

QString modLine(const File &file)
{
    const QString platform = file.platform.trimmed().toLower();
    if (platform != QStringLiteral("modrinth") && platform != QStringLiteral("curseforge")
        && platform != QStringLiteral("ftb"))
        return QString();
    const QString projectId = file.projectId.trimmed();
    const QString versionId = file.versionId.trimmed();
    const QString path = file.path;
    if (projectId.isEmpty() || versionId.isEmpty() || path.isEmpty()) return QString();
    if (!safePath(path) || !path.startsWith(QStringLiteral("mods/"))) return QString();
    if (hasControl(projectId) || hasControl(versionId) || hasNul(path)) return QString();

    QJsonObject obj;
    obj.insert(QStringLiteral("platform"), platform);
    obj.insert(QStringLiteral("projectId"), projectId);
    obj.insert(QStringLiteral("versionId"), versionId);
    obj.insert(QStringLiteral("path"), path);
    auto putHash = [&](const QString &value, int length, const QString &key) -> bool {
        const QString text = value.trimmed();
        if (text.isEmpty()) return true;
        if (!validHex(text, length)) return false;
        obj.insert(key, text.toLower());
        return true;
    };
    if (!putHash(file.sha1, 40, QStringLiteral("sha1")) || !putHash(file.sha256, 64, QStringLiteral("sha256"))
        || !putHash(file.sha512, 128, QStringLiteral("sha512")))
        return QString();
    if (file.size >= 0) {
        if (file.size > kMaxItemBytes) return QString();
        obj.insert(QStringLiteral("size"), static_cast<double>(file.size));
    }
    if (!file.title.isEmpty()) {
        if (hasNul(file.title)) return QString();
        obj.insert(QStringLiteral("title"), file.title);
    }
    const QString alternatePlatform = file.alternatePlatform.trimmed().toLower();
    if (!alternatePlatform.isEmpty()) {
        if (alternatePlatform != QStringLiteral("modrinth") && alternatePlatform != QStringLiteral("curseforge")
            && alternatePlatform != QStringLiteral("ftb"))
            return QString();
        obj.insert(QStringLiteral("alternatePlatform"), alternatePlatform);
    }
    const QString alternateProjectId = file.alternateProjectId.trimmed();
    if (!alternateProjectId.isEmpty()) {
        if (hasControl(alternateProjectId)) return QString();
        obj.insert(QStringLiteral("alternateProjectId"), alternateProjectId);
    }
    const QString alternateVersionId = file.alternateVersionId.trimmed();
    if (!alternateVersionId.isEmpty()) {
        if (hasControl(alternateVersionId)) return QString();
        obj.insert(QStringLiteral("alternateVersionId"), alternateVersionId);
    }
    const QByteArray encoded = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(encoded);
}

bool parseModLine(const QString &line, File *file, QString *error)
{
    if (error) error->clear();
    if (!file) {
        setError(error, i18n::text("packmeta.record.missing_result"));
        return false;
    }
    const QString text = line.trimmed();
    if (text.isEmpty()) {
        setError(error, i18n::text("packmeta.record.empty"));
        return false;
    }
    if (text.toUtf8().size() > kMaxModLineBytes) {
        setError(error, i18n::text("packmeta.record.too_long"));
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        setError(error, i18n::text("packmeta.record.not_json_object"));
        return false;
    }
    const QJsonObject obj = document.object();
    for (const QString &forbidden : {QStringLiteral("url"), QStringLiteral("urls"), QStringLiteral("downloads"),
                                     QStringLiteral("downloadUrl"), QStringLiteral("remoteUrl")}) {
        if (obj.contains(forbidden)) {
            setError(error, i18n::text("packmeta.record.remote_url_forbidden"));
            return false;
        }
    }

    auto readString = [&](const QString &key, bool required, QString *out, const QString &label) -> bool {
        const QJsonValue value = obj.value(key);
        if (value.isUndefined() || value.isNull()) {
            if (required) {
                setError(error, i18n::text("packmeta.record.missing_field").arg(label));
                return false;
            }
            return true;
        }
        if (!value.isString()) {
            setError(error, i18n::text("packmeta.record.field_not_string").arg(label));
            return false;
        }
        const QString raw = value.toString();
        if (hasControl(raw)) {
            setError(error, i18n::text("packmeta.record.field_invalid_chars").arg(label));
            return false;
        }
        *out = raw;
        return true;
    };

    File parsed;
    if (!readString(QStringLiteral("platform"), true, &parsed.platform, QStringLiteral("platform"))) return false;
    parsed.platform = parsed.platform.trimmed().toLower();
    if (parsed.platform != QStringLiteral("modrinth") && parsed.platform != QStringLiteral("curseforge")
        && parsed.platform != QStringLiteral("ftb")) {
        setError(error, i18n::text("packmeta.record.unsupported_platform").arg(parsed.platform));
        return false;
    }
    if (!readString(QStringLiteral("projectId"), true, &parsed.projectId, QStringLiteral("projectId"))) return false;
    if (!readString(QStringLiteral("versionId"), true, &parsed.versionId, QStringLiteral("versionId"))) return false;
    if (!readString(QStringLiteral("path"), true, &parsed.path, QStringLiteral("path"))) return false;
    parsed.projectId = parsed.projectId.trimmed();
    parsed.versionId = parsed.versionId.trimmed();
    if (parsed.projectId.isEmpty()) {
        setError(error, i18n::text("packmeta.record.missing_project_id"));
        return false;
    }
    if (parsed.versionId.isEmpty()) {
        setError(error, i18n::text("packmeta.record.missing_version_id"));
        return false;
    }
    if (!safePath(parsed.path)) {
        setError(error, i18n::text("packmeta.record.unsafe_path").arg(parsed.path));
        return false;
    }
    if (!parsed.path.startsWith(QStringLiteral("mods/"))) {
        setError(error, i18n::text("packmeta.record.path_not_in_mods").arg(parsed.path));
        return false;
    }

    auto readHash = [&](const QString &key, int length, QString *out) -> bool {
        QString value;
        if (!readString(key, false, &value, key)) return false;
        value = value.trimmed();
        if (value.isEmpty()) return true;
        if (!validHex(value, length)) {
            setError(error, i18n::text("packmeta.record.invalid_hash").arg(key));
            return false;
        }
        *out = value.toLower();
        return true;
    };
    if (!readHash(QStringLiteral("sha1"), 40, &parsed.sha1)
        || !readHash(QStringLiteral("sha256"), 64, &parsed.sha256)
        || !readHash(QStringLiteral("sha512"), 128, &parsed.sha512))
        return false;

    const QJsonValue sizeValue = obj.value(QStringLiteral("size"));
    if (!sizeValue.isUndefined() && !sizeValue.isNull()) {
        if (!sizeValue.isDouble()) {
            setError(error, i18n::text("packmeta.record.size_not_number"));
            return false;
        }
        const double number = sizeValue.toDouble();
        if (!(number >= 0.0) || number > static_cast<double>(kMaxItemBytes) || std::floor(number) != number) {
            setError(error, i18n::text("packmeta.record.size_invalid"));
            return false;
        }
        parsed.size = static_cast<qint64>(number);
    }

    if (obj.contains(QStringLiteral("title"))) {
        const QJsonValue titleValue = obj.value(QStringLiteral("title"));
        if (!titleValue.isString() || hasNul(titleValue.toString())) {
            setError(error, i18n::text("packmeta.record.invalid_title"));
            return false;
        }
        parsed.title = titleValue.toString();
    }

    if (!readString(QStringLiteral("alternatePlatform"), false, &parsed.alternatePlatform,
                    QStringLiteral("alternatePlatform")))
        return false;
    parsed.alternatePlatform = parsed.alternatePlatform.trimmed().toLower();
    if (!parsed.alternatePlatform.isEmpty() && parsed.alternatePlatform != QStringLiteral("modrinth")
        && parsed.alternatePlatform != QStringLiteral("curseforge") && parsed.alternatePlatform != QStringLiteral("ftb")) {
        setError(error, i18n::text("packmeta.record.unsupported_alternate_platform").arg(parsed.alternatePlatform));
        return false;
    }
    if (!readString(QStringLiteral("alternateProjectId"), false, &parsed.alternateProjectId,
                    QStringLiteral("alternateProjectId")))
        return false;
    if (!readString(QStringLiteral("alternateVersionId"), false, &parsed.alternateVersionId,
                    QStringLiteral("alternateVersionId")))
        return false;
    parsed.alternateProjectId = parsed.alternateProjectId.trimmed();
    parsed.alternateVersionId = parsed.alternateVersionId.trimmed();
    parsed.required = true;
    parsed.source.clear();
    parsed.urls.clear();
    *file = parsed;
    return true;
}

} // namespace packs
