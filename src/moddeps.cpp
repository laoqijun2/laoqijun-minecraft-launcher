#include "moddeps.h"

#include "i18n.h"
#include "versionmeta.h"
#include "zip.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrlQuery>

#include <algorithm>
#include <climits>
#include <utility>

namespace {

constexpr qint64 kMaxJarBytes = 128LL * 1024 * 1024;
constexpr qint64 kMaxMetadataBytes = 4LL * 1024 * 1024;
constexpr qint64 kMaxJsonBytes = 16LL * 1024 * 1024;
constexpr int kMaxNestedJars = 512;
const QString kFabricApiProjectId = QStringLiteral("P7dR8mSH");
const QString kFabricApiSlug = QStringLiteral("fabric-api");
const QString kModrinthApiRoot = QStringLiteral("https://api.modrinth.com/v2/project/");
const QString kModrinthCdnHost = QStringLiteral("cdn.modrinth.com");

ZipLimits jarZipLimits()
{
    ZipLimits limits;
    limits.maxArchiveBytes = kMaxJarBytes;
    limits.maxEntryBytes = kMaxJarBytes;
    limits.maxTotalBytes = 512LL * 1024 * 1024;
    limits.maxEntries = 20000;
    return limits;
}

QString sha1OfBytes(const QByteArray &data)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex());
}

// 流式计算文件 SHA1，避免为了校验把大 JAR 整个读进内存；失败时返回空字符串。
QString sha1OfFile(const QString &path, qint64 *sizeOut = nullptr)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    if (sizeOut) *sizeOut = file.size();
    QCryptographicHash hash(QCryptographicHash::Sha1);
    while (!file.atEnd()) {
        const auto chunk = file.read(1024 * 1024);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError) return {};
        hash.addData(chunk);
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool validSha1(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{40}$"));
    return pattern.match(value).hasMatch();
}

bool validModId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z][A-Za-z0-9_-]{1,63}$"));
    return pattern.match(id).hasMatch();
}

bool safeEntryName(const QString &name)
{
    return mcmeta::safeRelative(name) && !name.contains('/') && !name.contains('\\')
        && !name.startsWith('.');
}

bool matchesFile(const QString &path, const QString &sha1, qint64 size)
{
    const QFileInfo info(path);
    if (!info.isFile()) return false;
    if (size >= 0 && info.size() != size) return false;
    if (sha1.isEmpty()) return true;
    return sha1OfFile(path) == sha1;
}

// ---- Fabric Loader 版本谓词 -------------------------------------------------

constexpr qint64 kWildcard = LLONG_MIN;

struct ParsedVersion {
    QVector<qint64> components;
    bool hasPrerelease = false;
    QString prerelease;
    bool semantic = false;
    QString raw;
};

bool isPrereleaseIdentifier(const QString &text)
{
    if (text.isEmpty()) return true;  // 版本末尾的 "-" 表示允许预发布
    static const QRegularExpression pattern(QStringLiteral("^[-0-9A-Za-z]+(\\.[-0-9A-Za-z]+)*$"));
    return pattern.match(text).hasMatch();
}

// 按 Fabric Loader 的 SemanticVersionImpl 规则解析：支持任意数量组件、预发布、
// 构建元数据（忽略）与 x/X/* 尾部通配符。非扩展 SemVer 字符串返回 semantic=false。
ParsedVersion parseFabricVersion(const QString &input, bool allowWildcard)
{
    ParsedVersion parsed;
    parsed.raw = input.trimmed();
    QString text = parsed.raw;
    const int plus = text.indexOf('+');
    if (plus >= 0) text = text.left(plus);
    const int dash = text.indexOf('-');
    if (dash >= 0) {
        parsed.hasPrerelease = true;
        parsed.prerelease = text.mid(dash + 1);
        text = text.left(dash);
        if (!isPrereleaseIdentifier(parsed.prerelease)) return parsed;
    }
    if (text.isEmpty() || text.startsWith('.') || text.endsWith('.')) return parsed;
    const auto parts = text.split('.');
    if (parts.isEmpty()) return parsed;
    bool wildcardSeen = false;
    for (int index = 0; index < parts.size(); ++index) {
        const auto part = parts.at(index);
        if (part.isEmpty()) return parsed;
        if (allowWildcard
            && (part == QStringLiteral("x") || part == QStringLiteral("X")
                || part == QStringLiteral("*"))) {
            if (parsed.hasPrerelease) return parsed;
            if (index == 0 || wildcardSeen) return parsed;
            // 只允许尾部通配符；1.x.2 这类中间通配符不是合法的扩展 SemVer。
            for (int rest = index + 1; rest < parts.size(); ++rest) {
                const auto tail = parts.at(rest);
                if (tail != QStringLiteral("x") && tail != QStringLiteral("X")
                    && tail != QStringLiteral("*"))
                    return parsed;
            }
            parsed.components.append(kWildcard);
            wildcardSeen = true;
            // 1.x.x 与 1.x 等价：截断第一个通配符之后的多余通配符。
            break;
        }
        if (wildcardSeen) return parsed;
        bool ok = false;
        const auto value = part.toLongLong(&ok);
        if (!ok || value < 0) return parsed;
        parsed.components.append(value);
    }
    if (parsed.components.isEmpty() || parsed.components.first() == kWildcard) return parsed;
    parsed.semantic = true;
    return parsed;
}

qint64 componentAt(const ParsedVersion &version, int index)
{
    return index < version.components.size() ? version.components.at(index) : 0;
}

bool hasWildcard(const ParsedVersion &version)
{
    return !version.components.isEmpty() && version.components.last() == kWildcard;
}

int comparePrerelease(const QString &left, const QString &right)
{
    const auto leftParts = left.isEmpty() ? QStringList() : left.split('.');
    const auto rightParts = right.isEmpty() ? QStringList() : right.split('.');
    const int count = qMin(leftParts.size(), rightParts.size());
    static const QRegularExpression integer(QStringLiteral("^[0-9]+$"));
    for (int index = 0; index < count; ++index) {
        const auto a = leftParts.at(index);
        const auto b = rightParts.at(index);
        const bool aNumber = integer.match(a).hasMatch();
        const bool bNumber = integer.match(b).hasMatch();
        if (aNumber && bNumber) {
            if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
            const int compare = a.compare(b);
            if (compare != 0) return compare < 0 ? -1 : 1;
        } else if (aNumber) {
            return -1;
        } else if (bNumber) {
            return 1;
        } else {
            const int compare = a.compare(b);
            if (compare != 0) return compare < 0 ? -1 : 1;
        }
    }
    if (leftParts.size() == rightParts.size()) return 0;
    return leftParts.size() < rightParts.size() ? -1 : 1;
}

// 与 Fabric Loader 的 SemanticVersionImpl.compareTo 对应：组件补 0 比较，预发布小于
// 正式版，构建元数据不参与比较。
int compareSemantic(const ParsedVersion &left, const ParsedVersion &right)
{
    const int count = qMax(left.components.size(), right.components.size());
    for (int index = 0; index < count; ++index) {
        const qint64 a = componentAt(left, index);
        const qint64 b = componentAt(right, index);
        if (a != b) return a < b ? -1 : 1;
    }
    if (!left.hasPrerelease && !right.hasPrerelease) return 0;
    if (left.hasPrerelease && right.hasPrerelease)
        return comparePrerelease(left.prerelease, right.prerelease);
    return left.hasPrerelease ? -1 : 1;
}

struct PredicateTerm {
    QString op;  // >= <= > < = ~ ^
    ParsedVersion reference;
    bool nonSemantic = false;
    // a.b.c.x 需要展开成 >= 下限 与 < 上限两个条件。
    ParsedVersion lower;
    bool hasLower = false;
};

// 解析单个谓词项；返回 false 表示声明的版本约束不合法。
bool parsePredicateToken(const QString &token, PredicateTerm *term, QString *error)
{
    QString rest = token;
    term->op = QStringLiteral("=");
    for (const auto &op : {QStringLiteral(">="), QStringLiteral("<="), QStringLiteral(">"),
                           QStringLiteral("<"), QStringLiteral("="), QStringLiteral("~"),
                           QStringLiteral("^")}) {
        if (rest.startsWith(op)) {
            term->op = op;
            rest = rest.mid(op.size());
            break;
        }
    }
    if (rest.isEmpty()) {
        *error = i18n::text("mods.dependency.version.missing_number").arg(token);
        return false;
    }
    ParsedVersion reference = parseFabricVersion(rest, true);
    if (hasWildcard(reference)) {
        if (term->op != QStringLiteral("=")) {
            *error = i18n::text("mods.dependency.version.range_with_wildcard").arg(token);
            return false;
        }
        const int count = reference.components.size();
        if (count <= 1) {
            *error = i18n::text("mods.dependency.version.wildcard_only").arg(token);
            return false;
        }
        // 与 Fabric 的 VersionPredicateParser 一致：a.x -> ^a-，a.b.x -> ~a.b-，
        // a.b.c.x -> >=a.b.c- <a.b.(c+1)。
        QVector<qint64> base;
        for (int index = 0; index < count - 1; ++index)
            base.append(reference.components.at(index));
        ParsedVersion lowered;
        lowered.components = base;
        lowered.hasPrerelease = true;
        lowered.prerelease.clear();
        lowered.semantic = true;
        if (count > 3) {
            // 由调用方展开成两个条件：先在这里保留 >= 条件，另加 < 条件。
            term->op = QStringLiteral(">=");
            term->reference = lowered;
            // 上限通过一个伪版本项表达：调用方用 lower 标记。
            base.last() += 1;
            ParsedVersion upper;
            upper.components = base;
            upper.hasPrerelease = false;
            upper.semantic = true;
            term->lower = upper;
            term->hasLower = true;
        } else {
            term->op = count == 2 ? QStringLiteral("^") : QStringLiteral("~");
            term->reference = lowered;
        }
    } else if (!reference.semantic) {
        // 非扩展 SemVer 版本按纯字符串比较：只允许等值/含端点的运算符。
        if (term->op == QStringLiteral(">") || term->op == QStringLiteral("<")) {
            *error = i18n::text("mods.dependency.version.open_range_non_semantic").arg(token);
            return false;
        }
        term->nonSemantic = true;
        term->reference = reference;
        term->op = QStringLiteral("=");
    } else {
        term->reference = reference;
    }
    return true;
}

bool termMatches(const PredicateTerm &term, const ParsedVersion &actual)
{
    if (term.nonSemantic || !actual.semantic) {
        return actual.raw == term.reference.raw;
    }
    const int compare = compareSemantic(actual, term.reference);
    if (term.op == QStringLiteral(">=")) return compare >= 0;
    if (term.op == QStringLiteral("<=")) return compare <= 0;
    if (term.op == QStringLiteral(">")) return compare > 0;
    if (term.op == QStringLiteral("<")) return compare < 0;
    if (term.op == QStringLiteral("=")) return compare == 0;
    if (term.op == QStringLiteral("~")) {
        return compare >= 0 && componentAt(actual, 0) == componentAt(term.reference, 0)
            && componentAt(actual, 1) == componentAt(term.reference, 1);
    }
    if (term.op == QStringLiteral("^")) {
        return compare >= 0 && componentAt(actual, 0) == componentAt(term.reference, 0);
    }
    return false;
}

struct Requirement {
    QString modId;
    QStringList ranges;  // OR
};

bool isEnvId(const QString &id)
{
    return id == QStringLiteral("fabricloader") || id == QStringLiteral("minecraft")
        || id == QStringLiteral("java");
}

QString canonicalDepId(const QString &id)
{
    // Fabric API 从 1.19.2 起把模组 id 从 fabric 改为 fabric-api；旧模组仍声明 fabric。
    // 两者都只能由 Fabric API 这个已知来源满足，合并成一个依赖项避免重复下载。
    if (id == QStringLiteral("fabric")) return QStringLiteral("fabric-api");
    return id;
}

QString formatRanges(const QStringList &ranges)
{
    return ranges.join(i18n::text("mods.format.range_or"));
}

bool requirementSatisfied(const Requirement &requirement, const QString &version)
{
    for (const auto &range : requirement.ranges) {
        QString error;
        if (fabricVersionSatisfies(version, range, &error) && error.isEmpty()) return true;
    }
    return false;
}

QString requirementText(const Requirement &requirement)
{
    return QStringLiteral("%1: %2").arg(requirement.modId, formatRanges(requirement.ranges));
}

QString humanBytes(qint64 bytes)
{
    if (bytes < 0) return i18n::text("mods.size.unknown");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

QString defaultCacheDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/cache/moddeps");
}

// ---- JAR 元数据 -------------------------------------------------------------

bool parseDependencyMap(const QJsonValue &value, const QString &field,
                        QMap<QString, QStringList> *out, QString *error)
{
    if (value.isUndefined() || value.isNull()) return true;
    if (!value.isObject()) {
        *error = i18n::text("mods.dependency.metadata.field_not_object").arg(field);
        return false;
    }
    const auto object = value.toObject();
    for (auto it = object.begin(); it != object.end(); ++it) {
        const auto id = it.key();
        if (id.isEmpty() || id.contains(' ') || id.contains('/') || id.contains('\\')) {
            *error = i18n::text("mods.dependency.metadata.dependency_id_invalid").arg(field, id);
            return false;
        }
        QStringList ranges;
        if (it.value().isString()) {
            ranges << it.value().toString();
        } else if (it.value().isArray()) {
            for (const auto &entry : it.value().toArray()) {
                if (!entry.isString()) {
                    *error = i18n::text("mods.dependency.metadata.version_range_not_string")
                                 .arg(field, id);
                    return false;
                }
                ranges << entry.toString();
            }
        } else {
            *error = i18n::text("mods.dependency.metadata.version_range_not_string").arg(field, id);
            return false;
        }
        if (ranges.isEmpty()) {
            *error = i18n::text("mods.dependency.metadata.version_range_empty").arg(field, id);
            return false;
        }
        (*out).insert(id, ranges);
    }
    return true;
}

bool parseModIdList(const QJsonValue &value, const QString &field, QStringList *out,
                    QString *error)
{
    if (value.isUndefined() || value.isNull()) return true;
    if (!value.isArray()) {
        *error = i18n::text("mods.dependency.metadata.field_not_string_array").arg(field);
        return false;
    }
    for (const auto &entry : value.toArray()) {
        if (!entry.isString()) {
            *error = i18n::text("mods.dependency.metadata.list_entry_not_string").arg(field);
            return false;
        }
        const auto id = entry.toString();
        if (!validModId(id)) {
            *error = i18n::text("mods.dependency.metadata.mod_id_invalid").arg(field, id);
            return false;
        }
        out->append(id);
    }
    return true;
}

bool parseNestedJars(const QJsonValue &value, QStringList *out, QString *error)
{
    if (value.isUndefined() || value.isNull()) return true;
    if (!value.isArray()) {
        *error = i18n::text("mods.dependency.metadata.nested_jars_not_array");
        return false;
    }
    for (const auto &entry : value.toArray()) {
        if (!entry.isObject()) {
            *error = i18n::text("mods.dependency.metadata.nested_jar_entry_not_object");
            return false;
        }
        const auto file = entry.toObject().value(QStringLiteral("file")).toString();
        if (!mcmeta::safeRelative(file) || file.contains('\\')) {
            *error = i18n::text("mods.dependency.metadata.nested_jar_path_invalid").arg(file);
            return false;
        }
        if (out->size() >= kMaxNestedJars) {
            *error = i18n::text("mods.dependency.metadata.nested_jar_limit");
            return false;
        }
        out->append(file);
    }
    return true;
}

bool validateConstraints(const QMap<QString, QStringList> &map, const QString &field,
                         QString *error)
{
    for (auto it = map.begin(); it != map.end(); ++it) {
        if (it.value().isEmpty()) {
            *error = i18n::text("mods.dependency.metadata.constraint_range_missing").arg(field, it.key());
            return false;
        }
        for (const auto &range : it.value()) {
            QString parseError;
            fabricVersionSatisfies(QStringLiteral("0.0.0"), range, &parseError);
            if (!parseError.isEmpty()) {
                *error = i18n::text("mods.dependency.metadata.constraint_unparsable")
                             .arg(field, it.key(), range, parseError);
                return false;
            }
        }
    }
    return true;
}

bool scanNestedJarIds(const ModJarInfo &info, const QString &cacheDirectory,
                      QMap<QString, QString> *ids, QStringList *notes)
{
    ids->clear();
    if (info.nestedJars.isEmpty()) return true;
    if (!QDir().mkpath(cacheDirectory)) {
        if (notes) notes->append(i18n::text("mods.dependency.note.nested_cache_dir_failed"));
        return false;
    }
    QTemporaryDir temp(QDir(cacheDirectory).filePath(QStringLiteral("nested-XXXXXX")));
    if (!temp.isValid()) {
        if (notes) notes->append(i18n::text("mods.dependency.note.nested_temp_dir_failed"));
        return false;
    }
    int index = 0;
    bool any = false;
    for (const auto &nested : info.nestedJars) {
        if (index >= kMaxNestedJars) break;
        ++index;
        if (!mcmeta::safeRelative(nested) || nested.contains('\\')) continue;
        QByteArray jarBytes;
        bool found = false;
        QString readError;
        if (!readZipEntry(info.path, nested, &jarBytes, &found, &readError, jarZipLimits())) {
            if (notes) notes->append(i18n::text("mods.dependency.note.nested_jar_read_failed")
                                         .arg(info.fileName, nested, readError));
            continue;
        }
        if (!found || jarBytes.size() > kMaxJarBytes) continue;
        const auto tempPath = temp.filePath(QStringLiteral("nested-%1.jar").arg(index));
        QFile tempFile(tempPath);
        if (!tempFile.open(QIODevice::WriteOnly) || tempFile.write(jarBytes) != jarBytes.size())
            continue;
        tempFile.close();
        QByteArray body;
        bool metadataFound = false;
        QString metadataError;
        if (!readZipEntry(tempPath, QStringLiteral("fabric.mod.json"), &body, &metadataFound,
                          &metadataError, jarZipLimits())
            || !metadataFound || body.size() > kMaxMetadataBytes)
            continue;
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(body, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) continue;
        const auto object = document.object();
        if (object.value(QStringLiteral("schemaVersion")).toInt(-1) != 1) continue;
        const auto id = object.value(QStringLiteral("id")).toString();
        const auto version = object.value(QStringLiteral("version")).toString();
        if (!validModId(id) || version.isEmpty()) continue;
        ids->insert(id, version);
        any = true;
        if (object.value(QStringLiteral("provides")).isArray()) {
            for (const auto &entry : object.value(QStringLiteral("provides")).toArray()) {
                const auto provided = entry.toString();
                if (validModId(provided)) ids->insert(provided, version);
            }
        }
    }
    return any;
}

struct Provider {
    QString rootFile;
    QString rootPath;
    QString source;  // installed / chosen / planned
    QString sha1;
    ModJarInfo info;
    QString id;
    QString version;
};

void addProvidersFromInfo(QVector<Provider> *providers, const ModJarInfo &info,
                          const QString &source)
{
    QSet<QString> ids;
    if (validModId(info.id)) ids.insert(info.id);
    for (const auto &provided : info.provides) {
        if (validModId(provided)) ids.insert(provided);
    }
    for (const auto &id : ids) {
        Provider provider;
        provider.rootFile = info.fileName;
        provider.rootPath = info.path;
        provider.source = source;
        provider.sha1 = info.sha1;
        provider.info = info;
        provider.id = id;
        provider.version = info.version;
        providers->append(provider);
    }
}

QString providerSourceText(const Provider &provider)
{
    if (provider.source == QStringLiteral("installed"))
        return i18n::text("mods.dependency.source.installed").arg(provider.rootFile);
    if (provider.source == QStringLiteral("chosen"))
        return i18n::text("mods.dependency.source.chosen").arg(provider.rootFile);
    return i18n::text("mods.dependency.source.planned").arg(provider.info.name, provider.info.version);
}

// 同一次预览里，同一个 JAR 的同一提供 id 只保留一份（id 与 provides 可能指向同一个 id）。
QVector<Provider> matchingProviders(const QVector<Provider> &providers, const QString &canonical)
{
    QVector<Provider> matched;
    QSet<QString> seen;
    for (const auto &provider : providers) {
        const auto provided = canonicalDepId(provider.id);
        if (provided != canonical) continue;
        const auto key = provider.sha1 + '\n' + provided + '\n' + provider.version;
        if (seen.contains(key)) continue;
        seen.insert(key);
        matched.append(provider);
    }
    return matched;
}

struct EnvContext {
    QString gameVersion;
    QString loaderName;
    QString loaderVersion;
    int javaMajor = 0;
    QString javaVersion;

    bool hasFabricLoader() const
    {
        return loaderName == QStringLiteral("Fabric Loader") && !loaderVersion.isEmpty();
    }
};

QStringList environmentFailures(const ModJarInfo &info, const EnvContext &env)
{
    QStringList failures;
    for (auto it = info.depends.begin(); it != info.depends.end(); ++it) {
        if (!isEnvId(it.key())) continue;
        const Requirement requirement{info.id, it.value()};
        QString actual;
        if (it.key() == QStringLiteral("fabricloader")) {
            if (!env.hasFabricLoader()) {
                failures << i18n::text("mods.dependency.env.loader_required_missing")
                                .arg(formatRanges(it.value()));
                continue;
            }
            actual = env.loaderVersion;
        } else if (it.key() == QStringLiteral("minecraft")) {
            if (env.gameVersion.isEmpty()) {
                failures << i18n::text("mods.dependency.env.minecraft_required_unknown")
                                .arg(formatRanges(it.value()));
                continue;
            }
            actual = env.gameVersion;
        } else if (it.key() == QStringLiteral("java")) {
            if (env.javaMajor <= 0) {
                failures << i18n::text("mods.dependency.env.java_required_unknown")
                                .arg(formatRanges(it.value()));
                continue;
            }
            actual = QString::number(env.javaMajor);
        }
        if (!requirementSatisfied(requirement, actual)) {
            failures << i18n::text("mods.dependency.env.requirement_failed")
                            .arg(it.key(), formatRanges(it.value()), actual);
        }
    }
    return failures;
}

// ---- Modrinth 官方 Fabric API 来源 ------------------------------------------

struct Candidate {
    QString versionNumber;
    QString versionId;
    QString fileName;
    QUrl url;
    QString sha1;
    qint64 size = -1;
    QString published;
};

bool sourceAllowsModrinth(const DownloadSourcePolicy &policy)
{
    // Modrinth 是 Fabric API 的官方发布方；BMCLAPI 不镜像模组文件。自动模式与
    // 「仅官方源」允许取得；锁定「仅 BMCLAPI」时不能静默改用另一个来源。
    return policy.allows(DownloadSource::Official);
}

QString modrinthSourceGateMessage(const DownloadSourcePolicy &policy)
{
    return i18n::text("mods.dependency.download.source_gated")
        .arg(policy.name());
}

// 把完整内容发布到缓存；成功后清掉断点与 validator。
bool publishCachedJar(const QString &target, const QString &partPath, const QString &validatorPath,
                      const QByteArray &content, const QString &sha1, qint64 size,
                      const QString &cacheDirectory, QString *error)
{
    if (content.size() != size) {
        *error = i18n::text("mods.dependency.download.size_mismatch").arg(size).arg(content.size());
        return false;
    }
    if (sha1OfBytes(content) != sha1) {
        *error = i18n::text("mods.dependency.download.sha1_mismatch");
        return false;
    }
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly) || file.write(content) != content.size() || !file.commit()) {
        *error = i18n::text("mods.dependency.download.cache_write_failed").arg(target, cacheDirectory);
        return false;
    }
    QFile::remove(partPath);
    QFile::remove(validatorPath);
    return true;
}

bool writeValidator(const QString &validatorPath, const QByteArray &validator)
{
    if (validator.isEmpty()) return true;
    QSaveFile file(validatorPath);
    return file.open(QIODevice::WriteOnly) && file.write(validator) == validator.size()
        && file.commit();
}

// 把 Content-Range 的断点内容存进缓存目录：已有完整缓存直接复用；中断留下的
// .part 与 ETag/Last-Modified 通过 DownloadResume 续传，最终仍以清单 SHA1 与大小核对。
bool ensureCachedFile(const QUrl &url, const QString &sha1, qint64 size,
                      const QString &cacheDirectory, const DownloadFetch &download,
                      const DownloadSourcePolicy &policy, QString *path, QString *error)
{
    if (!validSha1(sha1) || size < 0) {
        *error = i18n::text("mods.dependency.download.sha1_or_size_missing");
        return false;
    }
    if (!sourceAllowsModrinth(policy)) {
        *error = modrinthSourceGateMessage(policy);
        return false;
    }
    if (url.scheme() != QStringLiteral("https") || url.host() != kModrinthCdnHost) {
        *error = i18n::text("mods.dependency.download.unofficial_cdn").arg(url.toString());
        return false;
    }
    const auto dir = QDir(cacheDirectory).filePath(QStringLiteral("files"));
    if (!QDir().mkpath(dir)) {
        *error = i18n::text("mods.dependency.download.cache_dir_failed").arg(dir);
        return false;
    }
    const auto target = QDir(dir).filePath(sha1 + QStringLiteral(".jar"));
    const auto partPath = QDir(dir).filePath(sha1 + QStringLiteral(".part"));
    const auto validatorPath = QDir(dir).filePath(sha1 + QStringLiteral(".validator"));
    if (matchesFile(target, sha1, size)) {
        QFile::remove(partPath);
        QFile::remove(validatorPath);
        if (path) *path = target;
        return true;
    }
    if (!download) {
        *error = i18n::text("mods.dependency.download.not_configured");
        return false;
    }
    qint64 partSize = 0;
    QByteArray validator;
    const QFileInfo partInfo(partPath);
    if (partInfo.isFile() && partInfo.size() > 0 && partInfo.size() < size) {
        partSize = partInfo.size();
        QFile validatorFile(validatorPath);
        if (validatorFile.open(QIODevice::ReadOnly)) validator = validatorFile.readAll();
    } else if (partInfo.exists()) {
        QFile::remove(partPath);
        QFile::remove(validatorPath);
    }

    QString lastError;
    for (int attempt = 0; attempt < 4; ++attempt) {
        DownloadResume resume;
        resume.offset = partSize;
        resume.validator = validator;
        DownloadResponse response;
        QString fetchError;
        const bool ok = download(url, resume, &response, &fetchError);
        if (ok) {
            QByteArray content;
            if (resume.offset > 0 && response.partial) {
                QFile part(partPath);
                if (!part.open(QIODevice::ReadOnly)) {
                    *error = i18n::text("mods.dependency.download.resume_read_failed").arg(partPath);
                    return false;
                }
                const auto prefix = part.readAll();
                if (prefix.size() != resume.offset) {
                    QFile::remove(partPath);
                    QFile::remove(validatorPath);
                    *error = i18n::text("mods.dependency.download.resume_changed");
                    return false;
                }
                content = prefix + response.body;
            } else {
                // 服务端忽略 Range（200）时返回完整内容：旧断点作废，直接用本次正文核对。
                if (resume.offset > 0) {
                    QFile::remove(partPath);
                    QFile::remove(validatorPath);
                }
                content = response.body;
            }
            QString publishError;
            if (publishCachedJar(target, partPath, validatorPath, content, sha1, size,
                                 cacheDirectory, &publishError)) {
                if (path) *path = target;
                return true;
            }
            // 已按 Range 收到完整长度的内容但仍不够：保留合并后的前缀继续，而不是丢掉。
            if (response.partial && content.size() < size) {
                QSaveFile partFile(partPath);
                if (partFile.open(QIODevice::WriteOnly) && partFile.write(content) == content.size()
                    && partFile.commit()) {
                    partSize = content.size();
                    validator = response.validator;
                    writeValidator(validatorPath, validator);
                    lastError = publishError;
                    continue;
                }
            }
            *error = publishError;
            return false;
        }
        lastError = fetchError.isEmpty() ? i18n::text("mods.dependency.download.failed") : fetchError;
        const qint64 before = partSize;
        if (!response.body.isEmpty()) {
            if (resume.offset > 0 && response.partial) {
                QFile part(partPath);
                if (!part.open(QIODevice::Append) || part.write(response.body) != response.body.size()) {
                    *error = i18n::text("mods.dependency.download.resume_save_failed").arg(partPath);
                    return false;
                }
                part.close();
                partSize += response.body.size();
                if (!response.validator.isEmpty()) validator = response.validator;
            } else {
                QSaveFile partFile(partPath);
                if (!partFile.open(QIODevice::WriteOnly)
                    || partFile.write(response.body) != response.body.size() || !partFile.commit()) {
                    *error = i18n::text("mods.dependency.download.resume_save_failed").arg(partPath);
                    return false;
                }
                partSize = response.body.size();
                validator = response.validator;
            }
            writeValidator(validatorPath, validator);
            if (partSize >= size) {
                // 失败了但已收满：仍必须通过 SHA1/大小核对才发布。
                QFile part(partPath);
                if (part.open(QIODevice::ReadOnly)) {
                    const auto full = part.readAll();
                    part.close();
                    QString publishError;
                    if (publishCachedJar(target, partPath, validatorPath, full, sha1, size,
                                         cacheDirectory, &publishError)) {
                        if (path) *path = target;
                        return true;
                    }
                }
                QFile::remove(partPath);
                QFile::remove(validatorPath);
                partSize = 0;
                validator.clear();
            }
        }
        // 只有真正收到新内容（断点前进）才值得在同一轮继续续传；没有进展就交给调用方重试。
        if (partSize > before && partSize < size) continue;
        *error = lastError;
        return false;
    }
    *error = lastError.isEmpty() ? i18n::text("mods.dependency.download.failed") : lastError;
    return false;
}

struct FabricApiResolution {
    enum Outcome { Found, Conflict, Incompatible, Unresolved, Gated };
    Outcome outcome = Unresolved;
    QString error;
    QStringList notes;
    ModJarInfo info;
    QMap<QString, QString> nestedIds;
    QString fileName;
    QUrl url;
    QString sha1;
    qint64 size = -1;
    QString versionNumber;
    bool pendingVerification = false;
    bool cachedVerified = false;
};

QUrl modrinthVersionsUrl(const QString &project, const QString &gameVersion)
{
    QUrl url(kModrinthApiRoot + project + QStringLiteral("/version"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("game_versions"),
                       QStringLiteral("[\"%1\"]").arg(gameVersion));
    query.addQueryItem(QStringLiteral("loaders"), QStringLiteral("[\"fabric\"]"));
    url.setQuery(query);
    return url;
}

FabricApiResolution resolveFabricApi(const EnvContext &env,
                                     const QVector<Requirement> &requirements,
                                     const ModDependencySetup &setup,
                                     const QString &cacheDirectory,
                                     const QVector<Provider> &rootProviders, bool scanNested)
{
    FabricApiResolution result;
    if (!sourceAllowsModrinth(setup.sourcePolicy)) {
        result.outcome = FabricApiResolution::Gated;
        result.error = modrinthSourceGateMessage(setup.sourcePolicy);
        return result;
    }
    if (!env.hasFabricLoader()) {
        result.error = i18n::text("mods.dependency.fabric.not_fabric_instance");
        return result;
    }
    if (!setup.fetch) {
        result.error = i18n::text("mods.dependency.fabric.fetch_not_configured");
        return result;
    }
    QByteArray body;
    QString fetchError;
    if (!setup.fetch(modrinthVersionsUrl(kFabricApiSlug, env.gameVersion), &body, &fetchError)) {
        result.error = i18n::text("mods.dependency.fabric.query_failed").arg(fetchError);
        return result;
    }
    if (body.size() > kMaxJsonBytes) {
        result.error = i18n::text("mods.dependency.fabric.list_too_large");
        return result;
    }
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isArray()) {
        result.error = i18n::text("mods.dependency.fabric.list_invalid_json");
        return result;
    }

    QVector<Candidate> candidates;
    for (const auto &entry : document.array()) {
        const auto object = entry.toObject();
        if (object.value(QStringLiteral("project_id")).toString() != kFabricApiProjectId) {
            result.notes << i18n::text("mods.dependency.fabric.ignore_non_project");
            continue;
        }
        const auto status = object.value(QStringLiteral("status")).toString();
        if (status != QStringLiteral("listed") && status != QStringLiteral("archived")) {
            result.notes << i18n::text("mods.dependency.fabric.ignore_unlisted")
                                .arg(object.value(QStringLiteral("version_number")).toString(),
                                     status);
            continue;
        }
        const auto loaders = object.value(QStringLiteral("loaders")).toArray();
        bool supportsFabric = false;
        for (const auto &loader : loaders) {
            if (loader.toString() == QStringLiteral("fabric")) supportsFabric = true;
        }
        if (!supportsFabric) continue;
        const auto gameVersions = object.value(QStringLiteral("game_versions")).toArray();
        bool supportsGame = false;
        for (const auto &game : gameVersions) {
            if (game.toString() == env.gameVersion) supportsGame = true;
        }
        if (!supportsGame) continue;

        Candidate candidate;
        candidate.versionNumber = object.value(QStringLiteral("version_number")).toString();
        candidate.versionId = object.value(QStringLiteral("id")).toString();
        candidate.published = object.value(QStringLiteral("date_published")).toString();
        if (candidate.versionNumber.isEmpty() || candidate.versionId.isEmpty()) continue;
        QJsonObject chosenFile;
        bool haveFile = false;
        for (const auto &fileValue : object.value(QStringLiteral("files")).toArray()) {
            const auto file = fileValue.toObject();
            if (!file.value(QStringLiteral("primary")).toBool() && haveFile) continue;
            if (!file.value(QStringLiteral("filename")).toString().endsWith(QStringLiteral(".jar")))
                continue;
            chosenFile = file;
            haveFile = true;
            if (file.value(QStringLiteral("primary")).toBool()) break;
        }
        if (!haveFile) {
            result.notes << i18n::text("mods.dependency.fabric.ignore_missing_jar")
                                .arg(candidate.versionNumber);
            continue;
        }
        candidate.fileName = chosenFile.value(QStringLiteral("filename")).toString();
        candidate.sha1 = chosenFile.value(QStringLiteral("hashes")).toObject()
                             .value(QStringLiteral("sha1")).toString().toLower();
        candidate.size = chosenFile.value(QStringLiteral("size")).toVariant().toLongLong();
        const QUrl url(chosenFile.value(QStringLiteral("url")).toString());
        candidate.url = url;
        const auto expectedPrefix = QStringLiteral("/data/%1/versions/").arg(kFabricApiProjectId);
        if (!safeEntryName(candidate.fileName) || !validSha1(candidate.sha1) || candidate.size < 0
            || !url.isValid() || url.scheme() != QStringLiteral("https")
            || url.host() != kModrinthCdnHost || !url.path().startsWith(expectedPrefix)) {
            result.notes << i18n::text("mods.dependency.fabric.ignore_invalid_file")
                                .arg(candidate.versionNumber);
            continue;
        }
        candidates.append(candidate);
    }

    if (candidates.isEmpty()) {
        result.error = i18n::text("mods.dependency.fabric.no_release")
                           .arg(env.gameVersion);
        return result;
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate &left, const Candidate &right) {
                         const int compare = fabricVersionCompare(left.versionNumber,
                                                                  right.versionNumber);
                         if (compare != 0) return compare > 0;
                         return left.published > right.published;
                     });

    bool sawConstraintMatch = false;
    bool sawCachedFailure = false;
    QStringList reasons;
    const auto filesDirectory = QDir(cacheDirectory).filePath(QStringLiteral("files"));
    for (const auto &candidate : candidates) {
        bool constraintsOk = true;
        for (const auto &requirement : requirements) {
            if (!requirementSatisfied(requirement, candidate.versionNumber)) {
                constraintsOk = false;
                break;
            }
        }
        if (!constraintsOk) {
            reasons << i18n::text("mods.dependency.fabric.candidate_constraint_mismatch").arg(candidate.versionNumber);
            continue;
        }
        sawConstraintMatch = true;
        // 预览不下载 JAR：本地有完整且 SHA1/大小匹配的缓存时读取它核对声明；
        // 没有缓存时只按 Modrinth 官方元数据选定候选，包身份、内部声明、内嵌模块与
        // 关联冲突留到确认取得该候选后核对。
        const auto cachedPath =
            QDir(filesDirectory).filePath(candidate.sha1 + QStringLiteral(".jar"));
        if (!matchesFile(cachedPath, candidate.sha1, candidate.size)) {
            result.outcome = FabricApiResolution::Found;
            result.pendingVerification = true;
            result.cachedVerified = false;
            result.versionNumber = candidate.versionNumber;
            result.fileName = candidate.fileName;
            result.url = candidate.url;
            result.sha1 = candidate.sha1;
            result.size = candidate.size;
            result.notes << i18n::text("mods.dependency.fabric.candidate_pending_verify")
                                .arg(candidate.versionNumber);
            return result;
        }
        ModJarInfo info;
        QString infoError;
        if (!readModJarMetadata(cachedPath, &info, &infoError) || !info.metadataValid) {
            sawCachedFailure = true;
            reasons << i18n::text("mods.dependency.fabric.cached_metadata_unconfirmed")
                           .arg(candidate.versionNumber, infoError);
            continue;
        }
        bool identityOk = info.id == QStringLiteral("fabric-api")
            || info.id == QStringLiteral("fabric");
        for (const auto &provided : info.provides) {
            if (provided == QStringLiteral("fabric-api") || provided == QStringLiteral("fabric"))
                identityOk = true;
        }
        if (!identityOk || info.version != candidate.versionNumber) {
            sawCachedFailure = true;
            reasons << i18n::text("mods.dependency.fabric.cached_identity_mismatch")
                           .arg(candidate.versionNumber);
            continue;
        }
        const auto envFailures = environmentFailures(info, env);
        if (!envFailures.isEmpty()) {
            sawCachedFailure = true;
            reasons << i18n::text("mods.dependency.fabric.cached_env_mismatch")
                           .arg(candidate.versionNumber, envFailures.join(i18n::text("mods.format.semicolon_separator")));
            continue;
        }
        bool otherOk = true;
        for (auto it = info.depends.begin(); it != info.depends.end(); ++it) {
            if (isEnvId(it.key())) continue;
            bool provided = false;
            for (const auto &provider : rootProviders) {
                if (canonicalDepId(provider.id) != canonicalDepId(it.key())) continue;
                if (requirementSatisfied(Requirement{info.id, it.value()}, provider.version)) {
                    provided = true;
                    break;
                }
            }
            if (!provided) {
                otherOk = false;
                reasons << i18n::text("mods.dependency.fabric.cached_dependency_unknown")
                               .arg(candidate.versionNumber, it.key());
                break;
            }
        }
        if (!otherOk) {
            sawCachedFailure = true;
            continue;
        }
        result.outcome = FabricApiResolution::Found;
        result.cachedVerified = true;
        result.pendingVerification = false;
        result.versionNumber = candidate.versionNumber;
        info.fileName = candidate.fileName;  // 缓存文件以 SHA1 命名，展示与写入仍用发布文件名
        result.info = info;
        result.fileName = candidate.fileName;
        result.url = candidate.url;
        result.sha1 = candidate.sha1;
        result.size = candidate.size;
        if (scanNested && !info.nestedJars.isEmpty()) {
            QStringList nestedNotes;
            scanNestedJarIds(info, cacheDirectory, &result.nestedIds, &nestedNotes);
            result.notes << nestedNotes;
        }
        return result;
    }

    QString available;
    for (int index = 0; index < qMin(candidates.size(), 5); ++index) {
        if (index) available += i18n::text("mods.format.list_separator");
        available += candidates.at(index).versionNumber;
    }
    if (!sawConstraintMatch) {
        result.outcome = FabricApiResolution::Conflict;
        result.error = i18n::text("mods.dependency.fabric.no_constraint_match")
                           .arg(env.gameVersion, available.isEmpty() ? i18n::text("mods.dependency.text.none") : available,
                                reasons.join(i18n::text("mods.format.semicolon_separator")));
    } else {
        result.outcome = FabricApiResolution::Unresolved;
        result.error = i18n::text("mods.dependency.fabric.cached_candidates_failed")
                           .arg(reasons.join(i18n::text("mods.format.semicolon_separator")));
    }
    Q_UNUSED(sawCachedFailure);
    return result;
}

}  // namespace

// ---- 公开接口 ---------------------------------------------------------------

int fabricVersionCompare(const QString &left, const QString &right)
{
    const auto a = parseFabricVersion(left, false);
    const auto b = parseFabricVersion(right, false);
    if (a.semantic && b.semantic) return compareSemantic(a, b);
    return a.raw.compare(b.raw);
}

bool fabricVersionSatisfies(const QString &version, const QString &constraint, QString *error)
{
    if (error) error->clear();
    const auto predicate = constraint.trimmed();
    if (predicate.isEmpty() || predicate == QStringLiteral("*")) return true;
    const auto actual = parseFabricVersion(version, false);
    const auto tokens = predicate.split(QRegularExpression(QStringLiteral("\\s+")),
                                        Qt::SkipEmptyParts);
    for (const auto &token : tokens) {
        if (token == QStringLiteral("*")) continue;
        PredicateTerm term;
        QString parseError;
        if (!parsePredicateToken(token, &term, &parseError)) {
            if (error) *error = parseError;
            return false;
        }
        if (!termMatches(term, actual)) return false;
        if (term.hasLower) {
            PredicateTerm upper;
            upper.op = QStringLiteral("<");
            upper.reference = term.lower;
            upper.nonSemantic = false;
            if (!termMatches(upper, actual)) return false;
        }
    }
    return true;
}

bool readModJarMetadata(const QString &jarPath, ModJarInfo *info, QString *error)
{
    if (info) *info = ModJarInfo{};
    auto fail = [&](const QString &message) {
        if (info) info->error = message;
        if (error) *error = message;
        return false;
    };
    if (jarPath.trimmed().isEmpty()) return fail(i18n::text("mods.dependency.metadata.no_jar_path"));
    const QFileInfo fileInfo(jarPath);
    if (!fileInfo.isFile()) return fail(i18n::text("mods.dependency.metadata.file_not_found").arg(jarPath));
    if (fileInfo.size() > kMaxJarBytes)
        return fail(i18n::text("mods.dependency.metadata.file_too_large").arg(jarPath));
    if (info) {
        info->path = fileInfo.absoluteFilePath();
        info->fileName = fileInfo.fileName();
        info->size = fileInfo.size();
        qint64 size = 0;
        info->sha1 = sha1OfFile(info->path, &size);
        if (info->sha1.isEmpty()) return fail(i18n::text("mods.dependency.metadata.file_unreadable").arg(jarPath));
        info->size = size;
    }
    if (!info) return fail(i18n::text("mods.dependency.metadata.no_output"));

    QByteArray body;
    bool found = false;
    QString readError;
    if (!readZipEntry(info->path, QStringLiteral("fabric.mod.json"), &body, &found, &readError,
                      jarZipLimits())) {
        return fail(i18n::text("mods.dependency.metadata.jar_read_failed").arg(readError));
    }
    if (!found) {
        QByteArray quiltBody;
        bool quiltFound = false;
        QString quiltError;
        if (readZipEntry(info->path, QStringLiteral("quilt.mod.json"), &quiltBody, &quiltFound,
                         &quiltError, jarZipLimits())
            && quiltFound) {
            return fail(i18n::text("mods.dependency.metadata.quilt_only"));
        }
        return fail(i18n::text("mods.dependency.metadata.fabric_json_missing"));
    }
    info->metadataFound = true;
    if (body.size() > kMaxMetadataBytes)
        return fail(i18n::text("mods.dependency.metadata.fabric_json_too_large"));
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(i18n::text("mods.dependency.metadata.fabric_json_invalid")
                        .arg(parseError.errorString()));
    }
    const auto object = document.object();
    if (object.value(QStringLiteral("schemaVersion")).toInt(-1) != 1)
        return fail(i18n::text("mods.dependency.metadata.schema_version_invalid"));
    const auto id = object.value(QStringLiteral("id")).toString();
    const auto version = object.value(QStringLiteral("version")).toString();
    if (!validModId(id)) return fail(i18n::text("mods.dependency.metadata.mod_id_missing"));
    if (version.isEmpty()) return fail(i18n::text("mods.dependency.metadata.mod_version_missing"));

    QString fieldError;
    QMap<QString, QStringList> depends;
    QMap<QString, QStringList> breaks;
    QMap<QString, QStringList> conflicts;
    QStringList provides;
    QStringList nestedJars;
    if (!parseDependencyMap(object.value(QStringLiteral("depends")), QStringLiteral("depends"),
                            &depends, &fieldError)
        || !parseDependencyMap(object.value(QStringLiteral("breaks")), QStringLiteral("breaks"),
                               &breaks, &fieldError)
        || !parseDependencyMap(object.value(QStringLiteral("conflicts")),
                               QStringLiteral("conflicts"), &conflicts, &fieldError)
        || !parseModIdList(object.value(QStringLiteral("provides")), QStringLiteral("provides"),
                           &provides, &fieldError)
        || !parseNestedJars(object.value(QStringLiteral("jars")), &nestedJars, &fieldError)) {
        return fail(fieldError);
    }
    info->loader = QStringLiteral("fabric");
    info->id = id;
    info->name = object.value(QStringLiteral("name")).toString();
    if (info->name.isEmpty()) info->name = id;
    info->version = version;
    info->environment = object.value(QStringLiteral("environment")).toString();
    info->provides = provides;
    info->depends = depends;
    info->breaks = breaks;
    info->conflicts = conflicts;
    info->nestedJars = nestedJars;
    info->metadataValid = true;
    if (error) error->clear();
    return true;
}

ModDependencyApp::ModDependencyApp(ModDependencySetup setup) : config(std::move(setup)) {}

QString ModDependencyApp::cacheDirectory() const
{
    return config.cacheDirectory.isEmpty() ? defaultCacheDirectory() : config.cacheDirectory;
}

bool ModDependencyPreview::hasBlocking() const
{
    for (const auto &chosen : chosenMods) {
        if (chosen.blocking) return true;
    }
    for (const auto &entry : entries) {
        if (entry.blocking) return true;
    }
    return false;
}

bool ModDependencyPreview::hasChanges() const
{
    return modsToAdd() > 0 || dependenciesToDownload() > 0;
}

bool ModDependencyPreview::installable() const
{
    return ok && !hasBlocking();
}

int ModDependencyPreview::modsToAdd() const
{
    int count = 0;
    for (const auto &chosen : chosenMods) {
        if (chosen.action == QStringLiteral("add")) ++count;
    }
    return count;
}

int ModDependencyPreview::dependenciesToDownload() const
{
    int count = 0;
    for (const auto &entry : entries) {
        if (entry.installable && entry.state == QStringLiteral("missing")) ++count;
    }
    return count;
}

int ModDependencyPreview::pendingVerificationCount() const
{
    int count = 0;
    for (const auto &entry : entries) {
        if (entry.verifyAtConfirm
            && (entry.state == QStringLiteral("missing")
                || entry.state == QStringLiteral("verify")))
            ++count;
    }
    return count;
}

qint64 ModDependencyPreview::downloadBytes() const
{
    qint64 bytes = 0;
    QSet<QString> seen;
    for (const auto &entry : entries) {
        if (!entry.installable || entry.state != QStringLiteral("missing")) continue;
        const auto key = entry.sha1 + '\n' + entry.fileName;
        if (seen.contains(key)) continue;
        seen.insert(key);
        if (entry.size > 0) bytes += entry.size;
    }
    return bytes;
}

ModDependencyPreview ModDependencyApp::preview(const ModDependencyTarget &target,
                                               const QStringList &modFiles) const
{
    ModDependencyPreview preview;
    preview.modsDirectory = QFileInfo(target.modsDirectory).absoluteFilePath();
    preview.versionDirectory = QFileInfo(target.versionDirectory).absoluteFilePath();
    preview.javaMajor = target.javaMajor;
    preview.javaVersion = target.javaVersion;
    preview.selectedFiles = modFiles;
    auto fail = [&](const QString &message) {
        preview.ok = false;
        preview.error = message;
        return preview;
    };
    if (target.modsDirectory.trimmed().isEmpty())
        return fail(i18n::text("mods.dependency.preview.mods_dir_missing"));
    if (target.versionDirectory.trimmed().isEmpty())
        return fail(i18n::text("mods.dependency.preview.version_dir_missing"));
    if (modFiles.isEmpty()) return fail(i18n::text("mods.dependency.preview.no_mod_files"));
    if (QFileInfo::exists(preview.modsDirectory)
        && !QFileInfo(preview.modsDirectory).isDir())
        return fail(i18n::text("mods.dependency.preview.mods_path_not_dir").arg(preview.modsDirectory));

    mcmeta::LayeredVersion layered;
    QString versionError;
    if (!mcmeta::resolveVersion(preview.versionDirectory, &layered, &versionError)) {
        return fail(i18n::text("mods.dependency.preview.version_read_failed").arg(versionError));
    }
    EnvContext env;
    env.gameVersion = target.gameVersion.trimmed().isEmpty()
        ? (!layered.baseId.isEmpty() ? layered.baseId
                                     : QFileInfo(preview.versionDirectory).fileName())
        : target.gameVersion.trimmed();
    env.loaderName = layered.loaderName;
    env.loaderVersion = layered.loaderVersion;
    env.javaMajor = target.javaMajor;
    env.javaVersion = target.javaVersion;
    preview.gameVersion = env.gameVersion;
    preview.loaderName = env.loaderName;
    preview.loaderVersion = env.loaderVersion;

    // 1. 实例已有模组：只读，用于判断已满足、重复与冲突。
    QVector<ModInstalledMod> installed;
    if (QDir(preview.modsDirectory).exists()) {
        const auto names = QDir(preview.modsDirectory)
                               .entryList(QDir::Files | QDir::Readable, QDir::Name);
        for (const auto &name : names) {
            if (!name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive)) continue;
            ModInstalledMod item;
            QString metadataError;
            item.valid = readModJarMetadata(QDir(preview.modsDirectory).filePath(name),
                                            &item.info, &metadataError);
            installed.append(item);
        }
    }
    preview.installedMods = installed;

    // 2. 所选模组：读取真实声明；同一文件/同一内容去重，声明无法解析则列为待处理项。
    QVector<ModChosenMod> chosen;
    QSet<QString> seenPaths;
    QSet<QString> seenSha1;
    for (const auto &raw : modFiles) {
        const auto absolute = QFileInfo(raw).absoluteFilePath();
        if (seenPaths.contains(absolute)) {
            preview.notes << i18n::text("mods.dependency.note.duplicate_selection")
                                 .arg(QFileInfo(raw).fileName());
            continue;
        }
        seenPaths.insert(absolute);
        ModChosenMod item;
        QString metadataError;
        const bool readable = readModJarMetadata(absolute, &item.info, &metadataError);
        if (!readable) {
            item.action = QStringLiteral("invalid");
            item.blocking = true;
            item.note = metadataError.isEmpty() ? i18n::text("mods.dependency.note.metadata_unreadable") : metadataError;
            chosen.append(item);
            continue;
        }
        if (seenSha1.contains(item.info.sha1)) {
            preview.notes << i18n::text("mods.dependency.note.same_content")
                                 .arg(item.info.fileName);
            continue;
        }
        seenSha1.insert(item.info.sha1);
        QString invalidReason;
        if (!safeEntryName(item.info.fileName)) {
            invalidReason = i18n::text("mods.dependency.note.unsafe_file_name");
        } else if (!validateConstraints(item.info.depends, QStringLiteral("depends"),
                                        &invalidReason)
                   || !validateConstraints(item.info.breaks, QStringLiteral("breaks"),
                                           &invalidReason)
                   || !validateConstraints(item.info.conflicts, QStringLiteral("conflicts"),
                                           &invalidReason)) {
            // invalidReason 已填写
        }
        if (!invalidReason.isEmpty()) {
            item.action = QStringLiteral("invalid");
            item.blocking = true;
            item.note = i18n::text("mods.dependency.note.incomplete_declaration").arg(invalidReason);
            chosen.append(item);
            continue;
        }
        item.action = QStringLiteral("add");
        chosen.append(item);
    }
    if (chosen.isEmpty()) return fail(i18n::text("mods.dependency.preview.no_readable_files"));

    // 3. 决定每个所选模组的动作：待添加、已存在、冲突或声明不完整。
    QMap<QString, int> chosenById;
    for (int index = 0; index < chosen.size(); ++index) {
        auto &item = chosen[index];
        if (item.action != QStringLiteral("add")) continue;
        const auto id = item.info.id;
        if (chosenById.contains(id)) {
            const auto &previous = chosen.at(chosenById.value(id));
            if (previous.info.sha1 != item.info.sha1) {
                item.action = QStringLiteral("conflict");
                item.blocking = true;
                item.note = i18n::text("mods.dependency.note.duplicate_ids")
                                .arg(id, previous.info.fileName, item.info.fileName);
                continue;
            }
        } else {
            chosenById.insert(id, index);
        }
        const auto destination = QDir(preview.modsDirectory).filePath(item.info.fileName);
        if (QFileInfo::exists(destination)) {
            if (QFileInfo(destination).isFile()
                && matchesFile(destination, item.info.sha1, item.info.size)) {
                item.action = QStringLiteral("already-present");
                item.note = i18n::text("mods.dependency.note.same_file_present");
            } else {
                item.action = QStringLiteral("conflict");
                item.blocking = true;
                item.note = i18n::text("mods.dependency.note.same_name_conflict")
                                .arg(item.info.fileName);
            }
            continue;
        }
        bool handled = false;
        for (const auto &existing : installed) {
            if (!existing.valid || existing.info.id != id) continue;
            if (existing.info.sha1 == item.info.sha1) {
                item.action = QStringLiteral("already-present");
                item.note = i18n::text("mods.dependency.note.same_mod_installed")
                                .arg(existing.info.fileName);
            } else {
                item.action = QStringLiteral("conflict");
                item.blocking = true;
                item.note = i18n::text("mods.dependency.note.other_version_installed")
                                .arg(id, existing.info.fileName, existing.info.version);
            }
            handled = true;
            break;
        }
        if (handled) continue;
    }
    preview.chosenMods = chosen;

    // 4. 提供者：已安装的有效模组 + 本次会添加/已在实例中的所选模组。
    QVector<Provider> providers;
    for (const auto &existing : installed) {
        if (existing.valid) addProvidersFromInfo(&providers, existing.info, QStringLiteral("installed"));
    }
    for (const auto &item : chosen) {
        if (item.action == QStringLiteral("add") || item.action == QStringLiteral("already-present"))
            addProvidersFromInfo(&providers, item.info, QStringLiteral("chosen"));
    }

    // 5. 收集所选模组的依赖声明，按规范化 id 归并。
    QMap<QString, QVector<Requirement>> requirements;
    for (const auto &item : chosen) {
        if (item.action != QStringLiteral("add") && item.action != QStringLiteral("already-present"))
            continue;
        for (auto it = item.info.depends.begin(); it != item.info.depends.end(); ++it) {
            const auto canonical = canonicalDepId(it.key());
            requirements[canonical].append(Requirement{item.info.id, it.value()});
        }
    }

    QVector<ModDependencyEntry> entries;
    auto fillRequirements = [](ModDependencyEntry *entry,
                               const QVector<Requirement> &reqs) {
        for (const auto &requirement : reqs) {
            entry->constraints << requirementText(requirement);
            if (!entry->requiredBy.contains(requirement.modId))
                entry->requiredBy << requirement.modId;
        }
    };

    // 6. 环境：Fabric Loader、Minecraft、Java 单独列出，区分已满足与不兼容。
    {
        const auto reqs = requirements.value(QStringLiteral("fabricloader"));
        ModDependencyEntry entry;
        entry.id = QStringLiteral("fabricloader");
        entry.name = QStringLiteral("Fabric Loader");
        entry.role = QStringLiteral("loader");
        fillRequirements(&entry, reqs);
        if (env.hasFabricLoader()) {
            entry.version = env.loaderVersion;
            entry.source = i18n::text("mods.dependency.source.instance_loader_version");
            QStringList failures;
            for (const auto &requirement : reqs) {
                if (!requirementSatisfied(requirement, env.loaderVersion))
                    failures << requirementText(requirement);
            }
            if (failures.isEmpty()) {
                entry.state = QStringLiteral("satisfied");
                entry.note = reqs.isEmpty()
                    ? i18n::text("mods.dependency.env.loader_provided_default")
                    : i18n::text("mods.dependency.env.loader_satisfied").arg(env.loaderVersion);
            } else {
                entry.state = QStringLiteral("incompatible");
                entry.blocking = true;
                entry.note = i18n::text("mods.dependency.env.loader_incompatible")
                                 .arg(env.loaderVersion, failures.join(i18n::text("mods.format.semicolon_separator")));
            }
        } else if (!env.loaderName.isEmpty()) {
            entry.state = QStringLiteral("incompatible");
            entry.blocking = true;
            entry.source = i18n::text("mods.dependency.source.instance_loader");
            entry.note = i18n::text("mods.dependency.env.other_loader_unsupported")
                             .arg(env.loaderName);
        } else {
            entry.state = QStringLiteral("missing");
            entry.blocking = true;
            entry.source = i18n::text("mods.dependency.source.instance_no_loader");
            entry.note = i18n::text("mods.dependency.env.fabric_loader_missing");
        }
        entries.append(entry);
    }
    {
        const auto reqs = requirements.value(QStringLiteral("minecraft"));
        ModDependencyEntry entry;
        entry.id = QStringLiteral("minecraft");
        entry.name = QStringLiteral("Minecraft");
        entry.role = QStringLiteral("game");
        fillRequirements(&entry, reqs);
        if (env.gameVersion.isEmpty()) {
            entry.state = QStringLiteral("missing");
            entry.blocking = true;
            entry.note = i18n::text("mods.dependency.env.minecraft_unknown");
        } else {
            entry.version = env.gameVersion;
            entry.source = i18n::text("mods.dependency.source.instance_game_version");
            QStringList failures;
            for (const auto &requirement : reqs) {
                if (!requirementSatisfied(requirement, env.gameVersion))
                    failures << requirementText(requirement);
            }
            if (failures.isEmpty()) {
                entry.state = QStringLiteral("satisfied");
                entry.note = reqs.isEmpty() ? i18n::text("mods.dependency.source.instance_game_version")
                                            : i18n::text("mods.dependency.env.minecraft_satisfied")
                                                  .arg(env.gameVersion);
            } else {
                entry.state = QStringLiteral("incompatible");
                entry.blocking = true;
                entry.note = i18n::text("mods.dependency.env.minecraft_incompatible")
                                 .arg(env.gameVersion, failures.join(i18n::text("mods.format.semicolon_separator")));
            }
        }
        entries.append(entry);
    }
    {
        const auto reqs = requirements.value(QStringLiteral("java"));
        ModDependencyEntry entry;
        entry.id = QStringLiteral("java");
        entry.name = QStringLiteral("Java");
        entry.role = QStringLiteral("java");
        fillRequirements(&entry, reqs);
        if (env.javaMajor > 0) {
            entry.version = env.javaVersion.isEmpty() ? QString::number(env.javaMajor)
                                                      : env.javaVersion;
            entry.source = i18n::text("mods.dependency.source.instance_java");
            QStringList failures;
            for (const auto &requirement : reqs) {
                if (!requirementSatisfied(requirement, QString::number(env.javaMajor)))
                    failures << requirementText(requirement);
            }
            if (failures.isEmpty()) {
                entry.state = QStringLiteral("satisfied");
                entry.note = reqs.isEmpty()
                    ? i18n::text("mods.dependency.env.java_major_default").arg(env.javaMajor)
                    : i18n::text("mods.dependency.env.java_satisfied").arg(env.javaMajor);
            } else {
                entry.state = QStringLiteral("incompatible");
                entry.blocking = true;
                entry.note = i18n::text("mods.dependency.env.java_incompatible")
                                 .arg(env.javaMajor)
                                 .arg(failures.join(i18n::text("mods.format.semicolon_separator")));
            }
        } else {
            entry.state = QStringLiteral("unresolved");
            entry.blocking = !reqs.isEmpty();
            entry.note = reqs.isEmpty() ? i18n::text("mods.dependency.env.java_unknown_default")
                                        : i18n::text("mods.dependency.env.java_required_unknown_instance");
        }
        entries.append(entry);
    }

    // 7. 非环境依赖：已安装/所选模组提供 -> 已满足或冲突；Fabric API -> Modrinth 官方来源；
    //    其余无已知来源 -> 待处理项，不猜测。
    QHash<QString, QMap<QString, QString>> nestedCache;
    QSet<QString> scannedNested;
    auto scanProviderNested = [&](const QVector<Provider> &base, QVector<Provider> *all) {
        const int count = base.size();
        for (int index = 0; index < count; ++index) {
            const auto &provider = base.at(index);
            if (provider.info.nestedJars.isEmpty()) continue;
            if (scannedNested.contains(provider.sha1)) continue;
            scannedNested.insert(provider.sha1);
            QMap<QString, QString> ids;
            QStringList nestedNotes;
            scanNestedJarIds(provider.info, cacheDirectory(), &ids, &nestedNotes);
            nestedCache.insert(provider.sha1, ids);
            preview.notes << nestedNotes;
            for (auto it = ids.begin(); it != ids.end(); ++it) {
                Provider nested;
                nested.rootFile = provider.rootFile;
                nested.rootPath = provider.rootPath;
                nested.source = provider.source;
                nested.sha1 = provider.sha1;
                nested.info = provider.info;
                nested.id = it.key();
                nested.version = it.value();
                all->append(nested);
            }
        }
    };

    bool plannedApiPending = false;
    QString plannedApiVersion;
    for (auto it = requirements.begin(); it != requirements.end(); ++it) {
        const auto canonical = it.key();
        if (isEnvId(canonical)) continue;
        const auto &reqs = it.value();
        auto matched = matchingProviders(providers, canonical);
        if (matched.isEmpty()) {
            const auto base = providers;
            scanProviderNested(base, &providers);
            matched = matchingProviders(providers, canonical);
        }

        ModDependencyEntry entry;
        entry.id = canonical;
        entry.name = canonical == QStringLiteral("fabric-api") ? QStringLiteral("Fabric API")
                                                               : canonical;
        entry.role = canonical == QStringLiteral("fabric-api") ? QStringLiteral("api")
                                                               : QStringLiteral("mod");
        fillRequirements(&entry, reqs);

        if (!matched.isEmpty()) {
            const auto &provider = matched.first();
            entry.version = provider.version;
            entry.source = providerSourceText(provider);
            entry.installedSource = provider.source == QStringLiteral("installed");
            entry.fileName = provider.rootFile;
            entry.sha1 = provider.sha1;
            if (matched.size() > 1) {
                QStringList files;
                for (const auto &candidate : matched) files << candidate.rootFile;
                entry.state = QStringLiteral("conflict");
                entry.blocking = true;
                entry.note = i18n::text("mods.dependency.note.multiple_providers")
                                 .arg(canonical, files.join(i18n::text("mods.format.list_separator")));
            } else {
                const auto envFailures = environmentFailures(provider.info, env);
                if (!envFailures.isEmpty()) {
                    entry.state = QStringLiteral("incompatible");
                    entry.blocking = true;
                    entry.note = i18n::text("mods.dependency.note.provider_env_incompatible")
                                     .arg(provider.rootFile, provider.info.version,
                                          envFailures.join(i18n::text("mods.format.semicolon_separator")));
                } else {
                    QStringList failing;
                    for (const auto &requirement : reqs) {
                        if (!requirementSatisfied(requirement, provider.version))
                            failing << requirementText(requirement);
                    }
                    if (!failing.isEmpty()) {
                        entry.state = QStringLiteral("conflict");
                        entry.blocking = true;
                        entry.note = provider.source == QStringLiteral("installed")
                            ? i18n::text("mods.dependency.note.installed_unsatisfied")
                                  .arg(provider.rootFile, provider.version,
                                       failing.join(i18n::text("mods.format.semicolon_separator")))
                            : i18n::text("mods.dependency.note.provider_unsatisfied")
                                  .arg(providerSourceText(provider), canonical,
                                       provider.version, failing.join(i18n::text("mods.format.semicolon_separator")));
                    } else {
                        entry.state = QStringLiteral("satisfied");
                        if (provider.source == QStringLiteral("planned")) {
                            entry.note = i18n::text("mods.dependency.note.planned_api_provider");
                        } else if (provider.version != provider.info.version) {
                            entry.note = i18n::text("mods.dependency.note.nested_provider")
                                             .arg(provider.rootFile);
                        } else {
                            entry.note = i18n::text("mods.dependency.note.provided_by").arg(provider.rootFile);
                        }
                    }
                }
            }
            entries.append(entry);
            continue;
        }

        if (canonical == QStringLiteral("fabric-api")) {
            bool scanNested = false;
            for (auto other = requirements.begin(); other != requirements.end(); ++other) {
                if (isEnvId(other.key()) || other.key() == QStringLiteral("fabric-api")) continue;
                if (matchingProviders(providers, other.key()).isEmpty()) {
                    scanNested = true;
                    break;
                }
            }
            const auto resolution = resolveFabricApi(env, reqs, config, cacheDirectory(),
                                                     providers, scanNested);
            if (resolution.outcome == FabricApiResolution::Found) {
                entry.state = QStringLiteral("missing");
                entry.installable = true;
                entry.verifyAtConfirm = true;
                entry.version = resolution.versionNumber;
                entry.source = i18n::text("mods.dependency.source.modrinth_fabric_api");
                entry.fileName = resolution.fileName;
                entry.url = resolution.url;
                entry.sha1 = resolution.sha1;
                entry.size = resolution.size;
                if (resolution.pendingVerification) {
                    entry.note = i18n::text("mods.dependency.fabric.pending_verify_note");
                    plannedApiPending = true;
                    plannedApiVersion = resolution.versionNumber;
                } else {
                    entry.note = i18n::text("mods.dependency.fabric.cached_verified_note");
                    // 本地缓存 JAR 的内嵌模块是明确依据，可作为本次会提供的模块列出。
                    addProvidersFromInfo(&providers, resolution.info, QStringLiteral("planned"));
                    for (auto nested = resolution.nestedIds.begin();
                         nested != resolution.nestedIds.end(); ++nested) {
                        Provider provider;
                        provider.rootFile = resolution.fileName;
                        provider.rootPath = resolution.info.path;
                        provider.source = QStringLiteral("planned");
                        provider.sha1 = resolution.sha1;
                        provider.info = resolution.info;
                        provider.id = nested.key();
                        provider.version = nested.value();
                        providers.append(provider);
                    }
                }
                preview.notes << resolution.notes;
            } else {
                entry.state = resolution.outcome == FabricApiResolution::Gated
                    ? QStringLiteral("blocked")
                    : resolution.outcome == FabricApiResolution::Conflict
                        ? QStringLiteral("conflict")
                        : resolution.outcome == FabricApiResolution::Incompatible
                            ? QStringLiteral("incompatible")
                            : QStringLiteral("unresolved");
                entry.blocking = true;
                entry.note = resolution.error;
                preview.notes << resolution.notes;
            }
            entries.append(entry);
            continue;
        }

        if (plannedApiPending) {
            // 预览没有下载 Fabric API JAR，没有明确子模块依据时不能声称它提供该依赖；
            // 保守列为待核实，由确认阶段读取候选 JAR 的内嵌模块核对。
            entry.state = QStringLiteral("verify");
            entry.verifyAtConfirm = true;
            entry.source = i18n::text("mods.dependency.source.pending_verify_api")
                               .arg(plannedApiVersion);
            entry.note = i18n::text("mods.dependency.note.pending_verification_note")
                             .arg(canonical,
                                  entry.constraints.isEmpty()
                                      ? i18n::text("mods.dependency.note.chosen_constraint_default")
                                      : entry.constraints.join(i18n::text("mods.format.semicolon_separator")));
        } else {
            entry.state = QStringLiteral("unresolved");
            entry.blocking = true;
            entry.source = i18n::text("mods.dependency.source.unknown");
            entry.note = i18n::text("mods.dependency.error.unknown_source")
                             .arg(canonical);
        }
        entries.append(entry);
    }

    // 8. breaks / conflicts：声明了不兼容的模组同时存在时列出双方，不自动移除或覆盖。
    {
        QVector<const ModChosenMod *> chosenValid;
        for (const auto &item : chosen) {
            if (item.action == QStringLiteral("add") || item.action == QStringLiteral("already-present"))
                chosenValid.append(&item);
        }
        QHash<QString, bool> reported;
        auto checkDeclarations = [&](const ModJarInfo &declarer, bool declarerInstalled) {
            const QVector<QPair<QString, QMap<QString, QStringList>>> fields{
                {QStringLiteral("breaks"), declarer.breaks},
                {QStringLiteral("conflicts"), declarer.conflicts},
            };
            for (const auto &field : fields) {
                for (auto it = field.second.begin(); it != field.second.end(); ++it) {
                    const auto target = canonicalDepId(it.key());
                    // 只报告与本次所选模组有关的冲突；已安装模组之间原有的问题不拦截本次添加。
                    const ModChosenMod *targetChosen = nullptr;
                    for (const auto *candidate : chosenValid) {
                        if (canonicalDepId(candidate->info.id) != target) continue;
                        targetChosen = candidate;
                        break;
                    }
                    if (!targetChosen) continue;
                    if (targetChosen->info.sha1 == declarer.sha1) continue;
                    bool matches = false;
                    for (const auto &range : it.value()) {
                        QString parseError;
                        if (fabricVersionSatisfies(targetChosen->info.version, range, &parseError)
                            && parseError.isEmpty()) {
                            matches = true;
                            break;
                        }
                    }
                    if (!matches) continue;
                    const auto key = declarer.id + '\n' + field.first + '\n' + target
                        + '\n' + targetChosen->info.version;
                    if (reported.contains(key)) continue;
                    reported.insert(key, true);
                    ModDependencyEntry entry;
                    entry.id = target;
                    entry.name = targetChosen->info.name;
                    entry.role = QStringLiteral("conflict");
                    entry.state = QStringLiteral("conflict");
                    entry.version = targetChosen->info.version;
                    entry.source = i18n::text("mods.dependency.source.chosen").arg(targetChosen->info.fileName);
                    entry.constraints << QStringLiteral("%1: %2").arg(declarer.id, formatRanges(it.value()));
                    entry.requiredBy << declarer.id;
                    entry.fileName = targetChosen->info.fileName;
                    entry.blocking = true;
                    entry.note = i18n::text("mods.dependency.conflict.declaration")
                                     .arg(declarer.id, field.first, target, targetChosen->info.version,
                                          declarerInstalled ? i18n::text("mods.dependency.conflict.declarer_installed")
                                                            : i18n::text("mods.dependency.conflict.declarer_chosen"));
                    entries.append(entry);
                }
            }
        };
        for (const auto &item : chosen) {
            if (item.action == QStringLiteral("add") || item.action == QStringLiteral("already-present"))
                checkDeclarations(item.info, false);
        }
        for (const auto &existing : installed) {
            if (!existing.valid) continue;
            checkDeclarations(existing.info, true);
        }
    }

    preview.entries = entries;
    preview.ok = true;
    return preview;
}

ModDependencyInstallResult ModDependencyApp::confirm(const ModDependencyPreview &preview) const
{
    ModDependencyInstallResult result;
    auto fail = [&](const QString &message) {
        result.ok = false;
        result.error = message;
        return result;
    };
    if (!preview.ok)
        return fail(i18n::text("mods.dependency.confirm.preview_not_ready").arg(preview.error));
    if (preview.hasBlocking()) {
        QStringList reasons;
        for (const auto &chosen : preview.chosenMods) {
            if (chosen.blocking && !chosen.note.isEmpty()) reasons << chosen.note;
        }
        for (const auto &entry : preview.entries) {
            if (entry.blocking) reasons << (entry.note.isEmpty() ? entry.id : entry.note);
        }
        return fail(i18n::text("mods.dependency.confirm.blocking_items")
                        .arg(reasons.join(i18n::text("mods.format.semicolon_separator"))));
    }
    const auto modsDir = preview.modsDirectory;
    if (modsDir.isEmpty()) return fail(i18n::text("mods.dependency.confirm.mods_dir_missing"));
    if (QFileInfo::exists(modsDir) && !QFileInfo(modsDir).isDir())
        return fail(i18n::text("mods.dependency.preview.mods_path_not_dir").arg(modsDir));

    struct PlannedWrite {
        QString destName;
        QString sourcePath;
        QUrl url;
        QString sha1;
        qint64 size = -1;
        QString label;
        bool dependency = false;
        int entryIndex = -1;
    };
    QVector<PlannedWrite> writes;
    QSet<QString> writeNames;
    QSet<QString> reusedNames;
    auto addReused = [&](const QString &name) {
        if (name.isEmpty() || reusedNames.contains(name)) return;
        reusedNames.insert(name);
        result.reusedFiles << name;
        ++result.reused;
    };

    // 所选模组：重新核对来源未变化、目标未被占用、已有文件未被覆盖。
    for (const auto &chosen : preview.chosenMods) {
        if (chosen.action == QStringLiteral("invalid") || chosen.action == QStringLiteral("conflict"))
            return fail(chosen.note.isEmpty() ? i18n::text("mods.dependency.confirm.chosen_conflict") : chosen.note);
        if (!matchesFile(chosen.info.path, chosen.info.sha1, chosen.info.size))
            return fail(i18n::text("mods.dependency.confirm.chosen_changed").arg(chosen.info.fileName));
        const auto destination = QDir(modsDir).filePath(chosen.info.fileName);
        if (chosen.action == QStringLiteral("already-present")) {
            bool present = matchesFile(destination, chosen.info.sha1, chosen.info.size);
            if (!present && QDir(modsDir).exists()) {
                const auto names = QDir(modsDir).entryList(QDir::Files, QDir::Name);
                for (const auto &name : names) {
                    if (matchesFile(QDir(modsDir).filePath(name), chosen.info.sha1,
                                    chosen.info.size)) {
                        present = true;
                        break;
                    }
                }
            }
            if (!present)
                return fail(i18n::text("mods.dependency.confirm.installed_mod_changed").arg(chosen.info.fileName));
            addReused(chosen.info.fileName);
            continue;
        }
        if (QFileInfo::exists(destination)) {
            if (matchesFile(destination, chosen.info.sha1, chosen.info.size)) {
                addReused(chosen.info.fileName);
                continue;
            }
            return fail(i18n::text("mods.dependency.confirm.name_conflict")
                            .arg(chosen.info.fileName));
        }
        // 同一 mod id 不能已有其它版本；预览之后出现的手动添加同样不能被覆盖。
        if (QDir(modsDir).exists()) {
            const auto names = QDir(modsDir).entryList(QDir::Files, QDir::Name);
            for (const auto &name : names) {
                if (!name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive)) continue;
                ModJarInfo existing;
                if (!readModJarMetadata(QDir(modsDir).filePath(name), &existing)) continue;
                if (existing.id != chosen.info.id || existing.sha1 == chosen.info.sha1) continue;
                return fail(i18n::text("mods.dependency.confirm.other_version_installed")
                                .arg(chosen.info.id, name));
            }
        }
        if (writeNames.contains(chosen.info.fileName))
            return fail(i18n::text("mods.dependency.confirm.duplicate_file_name").arg(chosen.info.fileName));
        writeNames.insert(chosen.info.fileName);
        writes.append(PlannedWrite{chosen.info.fileName, chosen.info.path, {}, chosen.info.sha1,
                                   chosen.info.size, chosen.info.fileName, false, -1});
    }

    // 前置库：只接受预览中已核对来源的待下载项；已满足项确认相关文件仍在；
    // 待核实项（无明确子模块依据）不单独下载，稍后对照实际取得的候选 JAR 核对。
    QVector<int> verifyEntries;
    for (int entryIndex = 0; entryIndex < preview.entries.size(); ++entryIndex) {
        const auto &entry = preview.entries.at(entryIndex);
        if (entry.state == QStringLiteral("satisfied")) {
            if (entry.installedSource && !entry.fileName.isEmpty()) {
                if (!QFileInfo::exists(QDir(modsDir).filePath(entry.fileName)))
                    return fail(i18n::text("mods.dependency.confirm.installed_mod_changed").arg(entry.fileName));
                addReused(entry.fileName);
            }
            continue;
        }
        if (entry.state == QStringLiteral("verify")) {
            verifyEntries.append(entryIndex);
            continue;
        }
        if (entry.state != QStringLiteral("missing")) {
            return fail(i18n::text("mods.dependency.confirm.unhandled_entry").arg(entry.id, entry.note));
        }
        if (!entry.installable || !validSha1(entry.sha1) || entry.size < 0
            || !safeEntryName(entry.fileName)
            || entry.url.scheme() != QStringLiteral("https")
            || entry.url.host() != kModrinthCdnHost) {
            return fail(i18n::text("mods.dependency.confirm.download_info_incomplete").arg(entry.id));
        }
        const auto destination = QDir(modsDir).filePath(entry.fileName);
        if (QFileInfo::exists(destination)) {
            if (matchesFile(destination, entry.sha1, entry.size)) {
                addReused(entry.fileName);
                continue;
            }
            return fail(i18n::text("mods.dependency.confirm.name_conflict")
                            .arg(entry.fileName));
        }
        if (writeNames.contains(entry.fileName)) {
            bool same = false;
            for (const auto &existing : writes) {
                if (existing.destName == entry.fileName && existing.sha1 == entry.sha1
                    && existing.size == entry.size) {
                    same = true;
                    break;
                }
            }
            if (!same)
                return fail(i18n::text("mods.dependency.confirm.duplicate_dependency_name")
                                .arg(entry.fileName));
            continue;
        }
        writeNames.insert(entry.fileName);
        writes.append(PlannedWrite{entry.fileName, {}, entry.url, entry.sha1, entry.size,
                                   entry.name, true, entryIndex});
    }

    bool hasDependencyWrite = false;
    for (const auto &write : writes) {
        if (write.dependency) hasDependencyWrite = true;
    }
    if (hasDependencyWrite && !sourceAllowsModrinth(config.sourcePolicy)) {
        return fail(i18n::text("mods.dependency.install.source_gated")
                        .arg(config.sourcePolicy.name()));
    }
    if (writes.isEmpty()) {
        result.ok = true;
        result.notes << i18n::text("mods.dependency.install.nothing_to_write_note");
        return result;
    }

    // 先把所有待下载项取到缓存；任何一项失败都不写入 mods 目录。
    // 只获取预览选定的候选（每个待下载项一个），不会回头下载其它版本。
    QSet<QString> downloadedShas;
    QSet<QString> newlyFetched;
    for (auto &write : writes) {
        if (!write.dependency) continue;
        const auto cachedFile =
            QDir(cacheDirectory()).filePath(QStringLiteral("files/") + write.sha1
                                            + QStringLiteral(".jar"));
        const bool existedBefore = matchesFile(cachedFile, write.sha1, write.size);
        QString cachedPath;
        QString downloadError;
        if (!ensureCachedFile(write.url, write.sha1, write.size, cacheDirectory(), config.download,
                              config.sourcePolicy, &cachedPath, &downloadError)) {
            return fail(i18n::text("mods.dependency.install.download_failed")
                            .arg(write.label, downloadError));
        }
        write.sourcePath = cachedPath;
        if (!existedBefore) newlyFetched.insert(write.sha1);
        if (!downloadedShas.contains(write.sha1)) {
            downloadedShas.insert(write.sha1);
            ++result.downloaded;
            result.bytes += write.size;
        }
    }
    auto removeNewlyFetched = [&]() {
        const auto dir = QDir(cacheDirectory()).filePath(QStringLiteral("files"));
        for (const auto &sha : newlyFetched) {
            QFile::remove(QDir(dir).filePath(sha + QStringLiteral(".jar")));
            QFile::remove(QDir(dir).filePath(sha + QStringLiteral(".part")));
            QFile::remove(QDir(dir).filePath(sha + QStringLiteral(".validator")));
        }
    };

    // 确认取得候选 JAR 后、写入实例前核对：包身份与版本、fabricloader/java/minecraft 声明、
    // 内嵌模块、必要的关联依赖以及双向不兼容声明；任何一项不符都保留原件并撤销本次缓存。
    EnvContext env;
    env.gameVersion = preview.gameVersion;
    env.loaderName = preview.loaderName;
    env.loaderVersion = preview.loaderVersion;
    env.javaMajor = preview.javaMajor;
    env.javaVersion = preview.javaVersion;
    struct PresentMod {
        ModJarInfo info;
        bool chosen = false;
    };
    QVector<PresentMod> presentMods;
    for (const auto &existing : preview.installedMods) {
        if (existing.valid) presentMods.append(PresentMod{existing.info, false});
    }
    for (const auto &chosen : preview.chosenMods) {
        if (chosen.action == QStringLiteral("add")
            || chosen.action == QStringLiteral("already-present"))
            presentMods.append(PresentMod{chosen.info, true});
    }
    auto addProvided = [](QMap<QString, QString> *map, const ModJarInfo &info,
                          const QMap<QString, QString> &nested) {
        if (validModId(info.id)) map->insert(info.id, info.version);
        for (const auto &provided : info.provides) {
            if (validModId(provided)) map->insert(provided, info.version);
        }
        for (auto it = nested.begin(); it != nested.end(); ++it) map->insert(it.key(), it.value());
    };
    auto providedVersion = [](const QMap<QString, QString> &map, const QString &depId,
                              QString *version) {
        const auto canonical = canonicalDepId(depId);
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (canonicalDepId(it.key()) != canonical) continue;
            if (version) *version = it.value();
            return true;
        }
        return false;
    };
    struct FetchedCandidate {
        int writeIndex = -1;
        int entryIndex = -1;
        ModJarInfo info;
        QMap<QString, QString> provided;
    };
    QVector<FetchedCandidate> fetched;
    for (int writeIndex = 0; writeIndex < writes.size(); ++writeIndex) {
        const auto &write = writes.at(writeIndex);
        if (!write.dependency) continue;
        const auto &entry = preview.entries.at(write.entryIndex);
        ModJarInfo info;
        QString metadataError;
        if (!readModJarMetadata(write.sourcePath, &info, &metadataError) || !info.metadataValid) {
            removeNewlyFetched();
            return fail(i18n::text("mods.dependency.install.candidate_metadata_failed")
                            .arg(write.destName, metadataError));
        }
        const auto canonicalEntry = canonicalDepId(entry.id);
        bool identityOk = canonicalDepId(info.id) == canonicalEntry;
        for (const auto &provided : info.provides) {
            if (canonicalDepId(provided) == canonicalEntry) identityOk = true;
        }
        const bool versionOk = canonicalEntry != QStringLiteral("fabric-api")
            || info.version == entry.version;
        if (!identityOk || !versionOk) {
            removeNewlyFetched();
            return fail(i18n::text("mods.dependency.install.candidate_identity_mismatch")
                            .arg(write.destName, entry.id, info.id, info.version));
        }
        const auto envFailures = environmentFailures(info, env);
        if (!envFailures.isEmpty()) {
            removeNewlyFetched();
            return fail(i18n::text("mods.dependency.install.candidate_env_mismatch")
                            .arg(write.destName, envFailures.join(i18n::text("mods.format.semicolon_separator"))));
        }
        QMap<QString, QString> nested;
        if (!info.nestedJars.isEmpty()) {
            QStringList nestedNotes;
            scanNestedJarIds(info, cacheDirectory(), &nested, &nestedNotes);
        }
        FetchedCandidate candidate;
        candidate.writeIndex = writeIndex;
        candidate.entryIndex = write.entryIndex;
        candidate.info = info;
        addProvided(&candidate.provided, info, nested);
        fetched.append(candidate);
    }
    QVector<QMap<QString, QString>> allProvided;
    for (const auto &present : presentMods) {
        QMap<QString, QString> map;
        addProvided(&map, present.info, {});
        allProvided.append(map);
    }
    for (const auto &candidate : fetched) allProvided.append(candidate.provided);
    auto declarationsHit = [&](const QMap<QString, QStringList> &declarations,
                               const QMap<QString, QString> &provided) -> QString {
        for (auto it = declarations.begin(); it != declarations.end(); ++it) {
            QString version;
            if (!providedVersion(provided, it.key(), &version)) continue;
            for (const auto &range : it.value()) {
                QString parseError;
                if (fabricVersionSatisfies(version, range, &parseError) && parseError.isEmpty())
                    return it.key();
            }
        }
        return {};
    };
    for (const auto &candidate : fetched) {
        const auto &info = candidate.info;
        const auto &write = writes.at(candidate.writeIndex);
        // 候选 JAR 自己的非环境依赖也必须由环境/已有模组/候选内嵌模块满足。
        for (auto it = info.depends.begin(); it != info.depends.end(); ++it) {
            if (isEnvId(it.key())) continue;
            const Requirement requirement{info.id, it.value()};
            bool satisfied = false;
            for (const auto &map : allProvided) {
                QString version;
                if (!providedVersion(map, it.key(), &version)) continue;
                if (requirementSatisfied(requirement, version)) {
                    satisfied = true;
                    break;
                }
            }
            if (!satisfied) {
                removeNewlyFetched();
                return fail(i18n::text("mods.dependency.install.candidate_dependency_unmet")
                                .arg(write.destName, it.key(), formatRanges(it.value())));
            }
        }
        // 候选声明的不兼容（breaks/conflicts）命中已有或所选模组时拒绝。
        for (const auto &present : presentMods) {
            if (present.info.sha1 == info.sha1) continue;
            QMap<QString, QString> provided;
            addProvided(&provided, present.info, {});
            const auto hitBreaks = declarationsHit(info.breaks, provided);
            const auto hitConflicts = declarationsHit(info.conflicts, provided);
            const auto hit = hitBreaks.isEmpty() ? hitConflicts : hitBreaks;
            if (!hit.isEmpty()) {
                removeNewlyFetched();
                return fail(i18n::text("mods.dependency.install.candidate_incompatible_declaration")
                                .arg(write.destName, present.info.name.isEmpty() ? present.info.fileName
                                                                                  : present.info.name,
                                     hit));
            }
        }
        // 已有或所选模组声明的不兼容命中候选提供的模块时拒绝。
        for (const auto &present : presentMods) {
            QMap<QString, QString> provided;
            addProvided(&provided, present.info, {});
            const auto hitBreaks = declarationsHit(present.info.breaks, candidate.provided);
            const auto hitConflicts = declarationsHit(present.info.conflicts, candidate.provided);
            const auto hit = hitBreaks.isEmpty() ? hitConflicts : hitBreaks;
            if (!hit.isEmpty()) {
                removeNewlyFetched();
                return fail(i18n::text("mods.dependency.install.existing_incompatible_declaration")
                                .arg(present.info.name.isEmpty() ? present.info.fileName
                                                                 : present.info.name,
                                     present.info.id, hit));
            }
        }
    }
    // 预览中没有明确子模块依据的待核实项，对照实际取得的候选 JAR 与已有模组核对。
    for (const int index : verifyEntries) {
        const auto &entry = preview.entries.at(index);
        bool satisfied = true;
        bool hadRequirement = false;
        for (const auto &chosen : preview.chosenMods) {
            if (chosen.action != QStringLiteral("add")
                && chosen.action != QStringLiteral("already-present"))
                continue;
            for (auto it = chosen.info.depends.begin(); it != chosen.info.depends.end(); ++it) {
                if (canonicalDepId(it.key()) != canonicalDepId(entry.id)) continue;
                hadRequirement = true;
                const Requirement requirement{chosen.info.id, it.value()};
                bool ok = false;
                for (const auto &map : allProvided) {
                    QString version;
                    if (!providedVersion(map, entry.id, &version)) continue;
                    if (requirementSatisfied(requirement, version)) {
                        ok = true;
                        break;
                    }
                }
                if (!ok) {
                    satisfied = false;
                    break;
                }
            }
            if (!satisfied) break;
        }
        if (!satisfied || !hadRequirement) {
            removeNewlyFetched();
            return fail(i18n::text("mods.dependency.install.pending_dependency_unverified")
                            .arg(entry.id, entry.constraints.join(i18n::text("mods.format.semicolon_separator"))));
        }
    }
    if (!fetched.isEmpty()) {
        QStringList names;
        for (const auto &candidate : fetched)
            names << QStringLiteral("%1 %2").arg(candidate.info.name, candidate.info.version);
        result.notes << i18n::text("mods.dependency.install.candidate_verified_note")
                            .arg(names.join(i18n::text("mods.format.list_separator")));
    }
    if (!verifyEntries.isEmpty())
        result.notes << i18n::text("mods.dependency.install.verified_pending_note")
                            .arg(verifyEntries.size());

    if (!QDir().mkpath(modsDir))
        return fail(i18n::text("mods.dependency.install.mods_dir_create_failed").arg(modsDir));

    // 全部先暂存到目标目录下的临时目录，校验通过后再逐个改名发布；已有文件永不覆盖。
    QTemporaryDir staging(QDir(modsDir).filePath(QStringLiteral(".moddeps-staging-XXXXXX")));
    if (!staging.isValid())
        return fail(i18n::text("mods.dependency.install.staging_dir_failed"));
    for (const auto &write : writes) {
        const auto staged = QDir(staging.path()).filePath(write.destName);
        if (!QFile::copy(write.sourcePath, staged))
            return fail(i18n::text("mods.dependency.install.staging_copy_failed").arg(write.label));
        if (!matchesFile(staged, write.sha1, write.size))
            return fail(i18n::text("mods.dependency.install.staging_verify_failed").arg(write.label));
    }

    QStringList added;
    auto rollback = [&]() {
        for (const auto &name : added) QFile::remove(QDir(modsDir).filePath(name));
    };
    for (const auto &write : writes) {
        const auto staged = QDir(staging.path()).filePath(write.destName);
        const auto destination = QDir(modsDir).filePath(write.destName);
        if (QFileInfo::exists(destination)) {
            if (matchesFile(destination, write.sha1, write.size)) {
                QFile::remove(staged);
                addReused(write.destName);
                continue;
            }
            rollback();
            return fail(i18n::text("mods.dependency.install.name_conflict_rolled_back")
                            .arg(write.destName));
        }
        // QFile::rename 在目标存在时不会覆盖；配合上面的检查，旧文件始终受保护。
        if (!QFile::rename(staged, destination)) {
            rollback();
            return fail(i18n::text("mods.dependency.install.write_failed_rolled_back").arg(write.destName));
        }
        added << write.destName;
    }
    for (const auto &write : writes) {
        const auto destination = QDir(modsDir).filePath(write.destName);
        if (!matchesFile(destination, write.sha1, write.size)) {
            rollback();
            return fail(i18n::text("mods.dependency.install.verify_failed_rolled_back").arg(write.destName));
        }
    }
    result.addedFiles = added;
    result.added = added.size();
    result.ok = true;
    return result;
}

QString modDependencyStateLabel(const QString &state)
{
    if (state == QStringLiteral("satisfied")) return i18n::text("mods.dependency.state.satisfied");
    if (state == QStringLiteral("missing")) return i18n::text("mods.dependency.state.missing");
    if (state == QStringLiteral("unresolved")) return i18n::text("mods.dependency.state.unresolved");
    if (state == QStringLiteral("conflict")) return i18n::text("mods.dependency.state.conflict");
    if (state == QStringLiteral("incompatible")) return i18n::text("mods.dependency.state.incompatible");
    if (state == QStringLiteral("invalid")) return i18n::text("mods.dependency.state.invalid");
    if (state == QStringLiteral("blocked")) return i18n::text("mods.dependency.state.blocked");
    if (state == QStringLiteral("verify")) return i18n::text("mods.dependency.state.verify");
    return state;
}

QString modChosenActionLabel(const QString &action)
{
    if (action == QStringLiteral("add")) return i18n::text("mods.dependency.action.add");
    if (action == QStringLiteral("already-present")) return i18n::text("mods.dependency.action.already_present");
    if (action == QStringLiteral("conflict")) return i18n::text("mods.dependency.action.conflict");
    if (action == QStringLiteral("invalid")) return i18n::text("mods.dependency.action.invalid");
    return action;
}

QString modDependencyRoleLabel(const QString &role)
{
    if (role == QStringLiteral("loader")) return QStringLiteral("Fabric Loader");
    if (role == QStringLiteral("game")) return i18n::text("mods.dependency.role.game");
    if (role == QStringLiteral("java")) return QStringLiteral("Java");
    if (role == QStringLiteral("api")) return i18n::text("mods.dependency.role.api");
    if (role == QStringLiteral("mod")) return i18n::text("mods.dependency.role.mod");
    if (role == QStringLiteral("conflict")) return i18n::text("mods.dependency.role.conflict");
    return role;
}

QString modDependencyPreviewText(const ModDependencyPreview &preview)
{
    if (!preview.ok)
        return i18n::text("mods.dependency.text.preview_failed").arg(preview.error);
    QStringList lines;
    QString target = i18n::text("mods.dependency.text.target").arg(preview.gameVersion);
    if (!preview.loaderName.isEmpty())
        target += i18n::text("mods.dependency.text.target_loader_suffix").arg(preview.loaderName, preview.loaderVersion);
    else
        target += i18n::text("mods.dependency.text.target_no_loader");
    target += preview.javaMajor > 0
        ? i18n::text("mods.dependency.text.target_java_suffix").arg(preview.javaVersion.isEmpty()
                                               ? QString::number(preview.javaMajor)
                                               : preview.javaVersion)
        : i18n::text("mods.dependency.text.target_java_unknown");
    target += i18n::text("mods.dependency.text.target_mods_suffix").arg(preview.modsDirectory);
    lines << target;

    lines << i18n::text("mods.dependency.text.chosen_heading");
    for (const auto &chosen : preview.chosenMods) {
        QString line;
        if (chosen.info.id.isEmpty()) {
            line = QStringLiteral("  [%1] %2")
                       .arg(modChosenActionLabel(chosen.action), chosen.info.fileName);
        } else {
            line = i18n::text("mods.dependency.text.chosen_line")
                       .arg(modChosenActionLabel(chosen.action), chosen.info.name,
                            chosen.info.id, chosen.info.version, chosen.info.fileName);
        }
        if (!chosen.note.isEmpty()) line += i18n::text("mods.format.inline_separator") + chosen.note;
        lines << line;
    }
    if (preview.chosenMods.isEmpty()) lines << i18n::text("mods.dependency.text.none_indented");

    if (!preview.installedMods.isEmpty()) {
        lines << i18n::text("mods.dependency.text.installed_heading");
        for (const auto &existing : preview.installedMods) {
            if (existing.valid) {
                lines << i18n::text("mods.dependency.text.installed_line")
                             .arg(existing.info.name, existing.info.id, existing.info.version,
                                  existing.info.fileName);
            } else {
                lines << i18n::text("mods.dependency.text.invalid_installed_line")
                             .arg(existing.info.fileName, existing.info.error);
            }
        }
    }

    lines << i18n::text("mods.dependency.text.entries_heading");
    for (const auto &entry : preview.entries) {
        QString line = QStringLiteral("  [%1] %2").arg(modDependencyStateLabel(entry.state),
                                                       entry.name);
        if (entry.id != entry.name) line += i18n::text("mods.dependency.text.entry_id_suffix").arg(entry.id);
        if (!entry.version.isEmpty()) line += QStringLiteral(" %1").arg(entry.version);
        if (!entry.source.isEmpty()) line += i18n::text("mods.dependency.text.entry_source_suffix").arg(entry.source);
        if (!entry.constraints.isEmpty())
            line += i18n::text("mods.dependency.text.entry_constraints_suffix").arg(entry.constraints.join(i18n::text("mods.format.semicolon_separator")));
        if (entry.installable) {
            line += i18n::text("mods.dependency.text.entry_file_suffix").arg(entry.fileName, humanBytes(entry.size));
        }
        if (!entry.note.isEmpty()) line += i18n::text("mods.format.inline_separator") + entry.note;
        lines << line;
    }

    QStringList pending;
    for (const auto &chosen : preview.chosenMods) {
        if (chosen.blocking && !chosen.note.isEmpty())
            pending << i18n::text("mods.dependency.text.pending_item").arg(chosen.info.fileName, chosen.note);
    }
    for (const auto &entry : preview.entries) {
        if (entry.blocking) pending << i18n::text("mods.dependency.text.pending_item").arg(entry.id, entry.note);
    }
    lines << (pending.isEmpty() ? i18n::text("mods.dependency.text.pending_none")
                                : i18n::text("mods.dependency.text.pending_list_prefix")
                                      + pending.join(i18n::text("mods.format.pending_item_separator")));
    if (preview.pendingVerificationCount() > 0) {
        lines << i18n::text("mods.dependency.text.pending_verify_summary")
                     .arg(preview.pendingVerificationCount());
    }

    QStringList summary;
    if (preview.modsToAdd() > 0)
        summary << i18n::text("mods.dependency.text.summary_mods").arg(preview.modsToAdd());
    if (preview.dependenciesToDownload() > 0) {
        summary << i18n::text("mods.dependency.text.summary_dependencies")
                       .arg(preview.dependenciesToDownload())
                       .arg(humanBytes(preview.downloadBytes()));
    }
    lines << i18n::text("mods.dependency.text.install_plan")
                 .arg(summary.isEmpty() ? i18n::text("mods.dependency.text.nothing_to_write")
                                        : summary.join(i18n::text("mods.format.comma_separator")));
    if (!preview.notes.isEmpty()) {
        lines << i18n::text("mods.dependency.text.notes_heading");
        for (const auto &note : preview.notes) lines << i18n::text("mods.format.note_bullet") + note;
    }
    return lines.join(QLatin1Char('\n'));
}

QString modDependencyInstallText(const ModDependencyInstallResult &result)
{
    if (!result.ok) return i18n::text("mods.dependency.text.install_failed").arg(result.error);
    QStringList lines;
    if (!result.addedFiles.isEmpty())
        lines << i18n::text("mods.dependency.text.installed_files").arg(result.addedFiles.join(i18n::text("mods.format.list_separator")));
    if (!result.reusedFiles.isEmpty())
        lines << i18n::text("mods.dependency.text.reused_files").arg(result.reusedFiles.join(i18n::text("mods.format.list_separator")));
    lines << i18n::text("mods.dependency.text.install_result")
                 .arg(result.added)
                 .arg(result.reused)
                 .arg(result.downloaded)
                 .arg(humanBytes(result.bytes));
    for (const auto &note : result.notes) lines << i18n::text("mods.dependency.text.note_line").arg(note);
    return lines.join(QLatin1Char('\n'));
}
