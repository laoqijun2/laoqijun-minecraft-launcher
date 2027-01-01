#include "compat.h"

#include "i18n.h"

#include "gameruntime.h"
#include "java.h"
#include "legacy.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUrl>

#include <algorithm>

namespace {

const QString kLedgerSchema = QStringLiteral("qt-minecraft-launcher/compat-evidence/1");
const QString kReportSchema = QStringLiteral("qt-minecraft-launcher/compat-report/1");

const QString kStatusVerified = QStringLiteral("verified");
const QString kStatusPending = QStringLiteral("pending-verification");
const QString kStatusLimitation = QStringLiteral("known-limitation");
const QString kStatusInputMissing = QStringLiteral("input-missing");

const QString kKindVanilla = QStringLiteral("vanilla");
const QString kKindComponent = QStringLiteral("component");
const QString kKindExternal = QStringLiteral("catalog-external");

const QString kRuntimeNative = QStringLiteral("native");
const QString kRuntimeCompatible = QStringLiteral("compatible-native");
const QString kRuntimeTranslated = QStringLiteral("translated");
const QString kRuntimeUnavailable = QStringLiteral("unavailable");

QString sha1Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QString sha256Hex(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString isoNow()
{
    return QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ"));
}

QJsonObject reason(const QString &code, const QString &detail, const QString &alternative = {})
{
    QJsonObject object{{QStringLiteral("code"), code}, {QStringLiteral("detail"), detail}};
    if (!alternative.isEmpty()) object.insert(QStringLiteral("alternative"), alternative);
    return object;
}

QJsonArray appendReason(QJsonArray array, const QString &code, const QString &detail,
                        const QString &alternative = {})
{
    array.append(reason(code, detail, alternative));
    return array;
}

QString statusZh(const QString &status)
{
    if (status == kStatusVerified) return i18n::text("compat.check.status.verified");
    if (status == kStatusPending) return i18n::text("compat.check.status.pending");
    if (status == kStatusLimitation) return i18n::text("compat.check.status.known_limitation");
    if (status == kStatusInputMissing) return i18n::text("compat.check.status.input_missing");
    return status;
}

QString normalizedPlatformName(QString value)
{
    value = value.trimmed().toLower();
    if (value == QStringLiteral("osx") || value == QStringLiteral("mac")
        || value == QStringLiteral("darwin"))
        return QStringLiteral("macos");
    return value;
}

const CompatTarget *findTarget(const QString &id)
{
    const auto targets = compatTargets();
    for (const auto &target : targets) {
        if (target.id == id) return &target;
    }
    return nullptr;
}

// 读取有大小上限的文件；不跟随符号链接以外的特殊文件。
struct ReadOutcome {
    bool exists = false;
    bool ok = false;
    bool tooLarge = false;
    qint64 size = -1;
    QByteArray bytes;
    QString error;
};

ReadOutcome readBounded(const QString &path, qint64 limit)
{
    ReadOutcome result;
    const QFileInfo info(path);
    result.exists = info.exists();
    if (!info.exists()) {
        result.error = i18n::text("compat.check.read.file_missing").arg(path);
        return result;
    }
    if (!info.isFile()) {
        result.error = i18n::text("compat.check.read.not_regular_file").arg(path);
        return result;
    }
    result.size = info.size();
    if (info.size() > limit) {
        result.tooLarge = true;
        result.error = i18n::text("compat.check.read.too_large")
                           .arg(path)
                           .arg(info.size())
                           .arg(limit);
        return result;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = i18n::text("compat.check.read.failed").arg(path, file.errorString());
        return result;
    }
    result.bytes = file.readAll();
    if (result.bytes.size() != info.size()) {
        result.error = i18n::text("compat.check.read.incomplete")
                           .arg(path)
                           .arg(result.bytes.size())
                           .arg(info.size());
        return result;
    }
    result.ok = true;
    return result;
}

struct PathResolution {
    QString path;
    QString source;
    bool found = false;
    QStringList tried;
};

// 解析 url-to-local.json / asset-index-map.json 里登记的工作区相对路径：
// 依次尝试显式工作区根（或当前目录）、从附加缓存路径推导的工作区根、附加缓存目录
// 本身，最后回退到约定目录（asset-indexes/<sha1>.json、java/all.json）。
PathResolution resolveMappedPath(const QString &mapped, const QString &mappedSource,
                                 const QString &workspaceRoot, const QString &auxDirectory,
                                 const QString &fallbackPath, const QString &fallbackSource)
{
    PathResolution resolution;
    auto tryPath = [&resolution](const QString &candidate, const QString &source) {
        if (candidate.isEmpty()) return false;
        const auto cleaned = QDir::cleanPath(candidate);
        if (!resolution.tried.contains(cleaned)) resolution.tried << cleaned;
        if (QFileInfo(cleaned).isFile()) {
            resolution.path = cleaned;
            resolution.source = source;
            resolution.found = true;
            return true;
        }
        return false;
    };
    if (!mapped.isEmpty()) {
        if (QFileInfo(mapped).isAbsolute()) {
            if (tryPath(mapped, mappedSource)) return resolution;
        } else {
            if (!workspaceRoot.isEmpty()
                && tryPath(QDir(workspaceRoot).filePath(mapped), mappedSource))
                return resolution;
            if (tryPath(QDir::current().filePath(mapped), mappedSource)) return resolution;
            if (!auxDirectory.isEmpty()) {
                const auto aux = QDir(auxDirectory).absolutePath();
                const auto marker = aux.lastIndexOf(QStringLiteral("/build/"));
                if (marker > 0) {
                    const auto derived = aux.left(marker);
                    if (tryPath(QDir(derived).filePath(mapped), mappedSource)) return resolution;
                }
                if (tryPath(QDir(aux).filePath(mapped), mappedSource)) return resolution;
            }
        }
    }
    if (tryPath(fallbackPath, fallbackSource)) return resolution;
    if (!mapped.isEmpty()) {
        const auto first = resolution.tried.isEmpty() ? mapped : resolution.tried.first();
        resolution.path = first;
    }
    return resolution;
}

QJsonArray stringsToJson(const QStringList &values)
{
    QJsonArray array;
    for (const auto &value : values) array.append(value);
    return array;
}

QJsonObject countersToJson(const QMap<QString, int> &counters)
{
    QJsonObject object;
    for (auto it = counters.constBegin(); it != counters.constEnd(); ++it)
        object.insert(it.key(), it.value());
    return object;
}

void bump(QMap<QString, int> &counters, const QString &key)
{
    counters[key] += 1;
}

// 目标平台上的条件参数规则求值。语义与 launch.cpp 的 arguments() 共用
// mcmeta::appliesToThisPlatform 的规则顺序，但按目标平台/游戏运行架构而不是本机求值。
bool argumentRuleAllows(const QJsonObject &entry, const CompatTarget &target,
                        const QString &gameArchitecture, int *featureRules)
{
    if (!entry.contains(QStringLiteral("rules"))) return true;
    const auto rules = entry.value(QStringLiteral("rules")).toArray();
    bool allowed = false;
    for (const auto &ruleValue : rules) {
        const auto rule = ruleValue.toObject();
        const auto os = rule.value(QStringLiteral("os")).toObject();
        if (os.contains(QStringLiteral("name"))) {
            QString name = os.value(QStringLiteral("name")).toString().trimmed().toLower();
            if (name == QStringLiteral("mac")) name = QStringLiteral("osx");
            if (name == QStringLiteral("macos")) name = QStringLiteral("osx");
            if (name != target.metadataPlatform) continue;
        }
        if (os.contains(QStringLiteral("arch"))) {
            if (mcmeta::architecture(os.value(QStringLiteral("arch")).toString())
                != gameArchitecture)
                continue;
        }
        if (rule.contains(QStringLiteral("features"))) {
            if (featureRules) ++(*featureRules);
            continue;
        }
        allowed = rule.value(QStringLiteral("action")).toString() == QStringLiteral("allow");
    }
    return allowed;
}

QStringList flattenedValues(const QJsonValue &value)
{
    if (value.isString()) return {value.toString()};
    QStringList values;
    if (value.isArray()) {
        for (const auto &item : value.toArray()) {
            if (item.isString()) values << item.toString();
        }
    }
    return values;
}

QStringList placeholdersIn(const QString &text)
{
    static const QRegularExpression expression(
        QStringLiteral("\\$\\{([A-Za-z_][A-Za-z0-9_]*)\\}"));
    QStringList names;
    auto match = expression.globalMatch(text);
    while (match.hasNext()) {
        const auto name = match.next().captured(1);
        if (!names.contains(name)) names << name;
    }
    return names;
}

QSet<QString> knownLaunchPlaceholders()
{
    static const QSet<QString> known{
        QStringLiteral("natives_directory"),   QStringLiteral("classpath"),
        QStringLiteral("launcher_name"),       QStringLiteral("launcher_version"),
        QStringLiteral("auth_player_name"),    QStringLiteral("version_name"),
        QStringLiteral("game_directory"),      QStringLiteral("assets_root"),
        QStringLiteral("library_directory"),   QStringLiteral("classpath_separator"),
        QStringLiteral("assets_index_name"),   QStringLiteral("auth_uuid"),
        QStringLiteral("auth_access_token"),   QStringLiteral("auth_session"),
        QStringLiteral("clientid"),            QStringLiteral("auth_xuid"),
        QStringLiteral("user_properties"),     QStringLiteral("user_type"),
        QStringLiteral("version_type"),        QStringLiteral("game_assets")};
    return known;
}

bool validSha1(const QString &value)
{
    static const QRegularExpression expression(QStringLiteral("^[0-9a-fA-F]{40}$"));
    return expression.match(value).hasMatch();
}

// ------------------------------- 证据台账 -------------------------------

struct Ledger {
    bool exists = false;
    bool ok = true;
    QString error;
    QByteArray bytes;
    QJsonObject root;
    QVector<CompatEvidenceRecord> records;
    QHash<QString, int> byKey;
    QString sha1;
    QString sha256;
};

Ledger loadLedger(const QString &path, qint64 maxBytes)
{
    Ledger ledger;
    if (path.isEmpty()) return ledger;
    const QFileInfo info(path);
    if (!info.exists()) return ledger; // 可选台账不存在：调用方决定是否报错
    auto read = readBounded(path, maxBytes);
    if (!read.ok) {
        ledger.ok = false;
        ledger.error = i18n::text("compat.check.ledger.read_failed").arg(read.error);
        return ledger;
    }
    ledger.exists = true;
    ledger.bytes = read.bytes;
    ledger.sha1 = sha1Hex(read.bytes);
    ledger.sha256 = sha256Hex(read.bytes);
    const auto document = QJsonDocument::fromJson(read.bytes);
    if (!document.isObject()) {
        ledger.ok = false;
        ledger.error = i18n::text("compat.check.ledger.not_json_object").arg(path);
        return ledger;
    }
    ledger.root = document.object();
    if (ledger.root.value(QStringLiteral("schema")).toString() != kLedgerSchema) {
        ledger.ok = false;
        ledger.error = i18n::text("compat.check.ledger.schema_mismatch").arg(kLedgerSchema, path);
        return ledger;
    }
    const auto raw = ledger.root.value(QStringLiteral("records"));
    if (!raw.isArray()) {
        ledger.ok = false;
        ledger.error = i18n::text("compat.check.ledger.missing_records").arg(path);
        return ledger;
    }
    const auto array = raw.toArray();
    for (int index = 0; index < array.size(); ++index) {
        const auto value = array.at(index);
        if (!value.isObject()) {
            ledger.ok = false;
            ledger.error = i18n::text("compat.check.ledger.record_not_object").arg(index + 1);
            return ledger;
        }
        CompatEvidenceRecord record;
        QString error;
        if (!CompatEvidenceRecord::fromJson(value.toObject(), &record, &error)) {
            ledger.ok = false;
            ledger.error = i18n::text("compat.check.ledger.record_invalid").arg(index + 1).arg(error);
            return ledger;
        }
        const auto key = record.key();
        if (ledger.byKey.contains(key)) {
            ledger.ok = false;
            ledger.error = i18n::text("compat.check.ledger.duplicate_key")
                               .arg(index + 1)
                               .arg(ledger.byKey.value(key) + 1)
                               .arg(key);
            return ledger;
        }
        ledger.byKey.insert(key, ledger.records.size());
        ledger.records.append(record);
    }
    return ledger;
}

bool writeLedger(const QString &path, const QJsonObject &templateRoot,
                 const QVector<CompatEvidenceRecord> &records, QString *error)
{
    QJsonObject root = templateRoot;
    root.insert(QStringLiteral("schema"), kLedgerSchema);
    if (!root.contains(QStringLiteral("note"))) root.insert(QStringLiteral("note"), i18n::source("compat.check.ledger_note"));
    QJsonArray array;
    for (const auto &record : records) array.append(record.toJson());
    root.insert(QStringLiteral("records"), array);

    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = i18n::text("compat.check.ledger.create_dir_failed").arg(info.absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = i18n::text("compat.check.ledger.write_failed").arg(path, file.errorString());
        return false;
    }
    const auto payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size() || !file.commit()) {
        if (error) *error = i18n::text("compat.check.ledger.write_incomplete").arg(path, file.errorString());
        return false;
    }
    return true;
}

QJsonObject attachedEvidenceJson(const CompatEvidenceRecord &record)
{
    QJsonObject object;
    object.insert(QStringLiteral("key"), record.key());
    object.insert(QStringLiteral("kind"), record.kind);
    object.insert(QStringLiteral("version"), record.version);
    object.insert(QStringLiteral("target"), record.target);
    object.insert(QStringLiteral("platform"), record.platform);
    object.insert(QStringLiteral("architecture"), record.architecture);
    object.insert(QStringLiteral("gameArchitecture"), record.gameArchitecture);
    object.insert(QStringLiteral("runtimeMode"), record.runtimeMode);
    QJsonObject java;
    java.insert(QStringLiteral("major"), record.javaMajor);
    java.insert(QStringLiteral("component"), record.javaComponent);
    object.insert(QStringLiteral("java"), java);
    object.insert(QStringLiteral("status"), record.status);
    object.insert(QStringLiteral("sourceMode"), record.evidence.sourceMode);
    object.insert(QStringLiteral("javaVersion"), record.evidence.javaVersion);
    object.insert(QStringLiteral("javaComponent"),
                  record.evidence.javaComponent.isEmpty() ? record.javaComponent
                                                          : record.evidence.javaComponent);
    object.insert(QStringLiteral("build"), record.evidence.build);
    object.insert(QStringLiteral("date"), record.evidence.date);
    object.insert(QStringLiteral("report"), record.evidence.report);
    object.insert(QStringLiteral("artifacts"), record.evidence.artifacts);
    object.insert(QStringLiteral("observation"), record.evidence.observation);
    object.insert(QStringLiteral("interactive"), record.evidence.interactive);
    object.insert(QStringLiteral("limitation"), record.evidence.limitation);
    object.insert(QStringLiteral("alternative"), record.evidence.alternative);
    if (!record.note.isEmpty()) object.insert(QStringLiteral("note"), record.note);
    if (!record.updatedAt.isEmpty()) object.insert(QStringLiteral("updatedAt"), record.updatedAt);
    return object;
}

// -------------------------------- 输入结构 --------------------------------

struct ManifestEntry {
    QString id;
    QString type;
    QString sha1;
    QString url;
    QString time;
    QString releaseTime;
    int complianceLevel = -1;
};

struct ManifestLoad {
    bool ok = false;
    QString error;
    QByteArray bytes;
    QString sha1;
    QString sha256;
    QVector<ManifestEntry> versions;
    QMap<QString, int> typeCounts;
    QString latestRelease;
    QString latestSnapshot;
};

ManifestLoad loadManifest(const QString &path, qint64 maxBytes, int maxVersions)
{
    ManifestLoad result;
    auto read = readBounded(path, maxBytes);
    if (!read.ok) {
        result.error = i18n::text("compat.check.manifest.read_failed").arg(read.error);
        return result;
    }
    result.bytes = read.bytes;
    result.sha1 = sha1Hex(read.bytes);
    result.sha256 = sha256Hex(read.bytes);
    const auto document = QJsonDocument::fromJson(read.bytes);
    if (!document.isObject()) {
        result.error = i18n::text("compat.check.manifest.not_json_object").arg(path);
        return result;
    }
    const auto root = document.object();
    const auto latest = root.value(QStringLiteral("latest")).toObject();
    result.latestRelease = latest.value(QStringLiteral("release")).toString();
    result.latestSnapshot = latest.value(QStringLiteral("snapshot")).toString();
    const auto versions = root.value(QStringLiteral("versions"));
    if (!versions.isArray()) {
        result.error = i18n::text("compat.check.manifest.missing_versions").arg(path);
        return result;
    }
    const auto array = versions.toArray();
    if (array.isEmpty()) {
        result.error = i18n::text("compat.check.manifest.empty").arg(path);
        return result;
    }
    if (array.size() > maxVersions) {
        result.error = i18n::text("compat.check.manifest.too_many")
                           .arg(array.size())
                           .arg(maxVersions);
        return result;
    }
    QSet<QString> ids;
    for (int index = 0; index < array.size(); ++index) {
        const auto item = array.at(index);
        if (!item.isObject()) {
            result.error = i18n::text("compat.check.manifest.entry_not_object").arg(index + 1);
            return result;
        }
        const auto object = item.toObject();
        ManifestEntry entry;
        entry.id = object.value(QStringLiteral("id")).toString();
        entry.type = object.value(QStringLiteral("type")).toString();
        entry.sha1 = object.value(QStringLiteral("sha1")).toString();
        entry.url = object.value(QStringLiteral("url")).toString();
        entry.time = object.value(QStringLiteral("time")).toString();
        entry.releaseTime = object.value(QStringLiteral("releaseTime")).toString();
        entry.complianceLevel = object.value(QStringLiteral("complianceLevel")).toInt(-1);
        if (entry.id.isEmpty()) {
            result.error = i18n::text("compat.check.manifest.entry_missing_id").arg(index + 1);
            return result;
        }
        if (ids.contains(entry.id)) {
            result.error = i18n::text("compat.check.manifest.duplicate_id").arg(entry.id);
            return result;
        }
        ids.insert(entry.id);
        bump(result.typeCounts, entry.type);
        result.versions.append(entry);
    }
    result.ok = true;
    return result;
}

struct SideInput {
    bool present = false;
    bool ok = true;
    QString error;
    QByteArray bytes;
    QString sha1;
    QString sha256;
    QJsonObject root;
};

SideInput loadSideInput(const QString &path, qint64 maxBytes)
{
    SideInput side;
    if (path.isEmpty()) return side;
    auto read = readBounded(path, maxBytes);
    if (!read.ok) {
        side.ok = false;
        side.error = read.error;
        return side;
    }
    side.present = true;
    side.bytes = read.bytes;
    side.sha1 = sha1Hex(read.bytes);
    side.sha256 = sha256Hex(read.bytes);
    const auto document = QJsonDocument::fromJson(read.bytes);
    if (!document.isObject()) {
        side.ok = false;
        side.error = i18n::text("compat.check.json.not_object");
        return side;
    }
    side.root = document.object();
    return side;
}

struct AuxState {
    bool given = false;
    QString directory;

    bool urlToLocalPresent = false;
    bool urlToLocalOk = false;
    QString urlToLocalPath;
    QString urlToLocalSha1;
    QString urlToLocalError;
    QHash<QString, QString> urlToLocal;

    bool assetIndexMapPresent = false;
    bool assetIndexMapOk = false;
    QString assetIndexMapPath;
    QString assetIndexMapSha1;
    QString assetIndexMapError;
    QJsonObject assetIndexByVersion;

    bool javaSummaryPresent = false;
    bool javaSummaryOk = false;
    QString javaSummaryPath;
    QString javaSummarySha1;
    QString javaSummaryError;
    QString javaSummaryAllJsonSha1;

    bool javaLoaded = false;
    bool javaPresent = false;
    bool javaOk = false;
    QString javaPath;
    QString javaSha1;
    QString javaSha256;
    qint64 javaBytes = -1;
    QByteArray javaBody;
    QString javaError;
    QJsonObject javaRoot;
    QHash<QString, QVector<JavaRuntimeEntry>> javaEntries;
    QHash<QString, QString> javaPlatformErrors;
    QHash<QString, bool> javaKeyPresent;
};

AuxState loadAuxMappings(const QString &directory, const CompatCheckOptions &options)
{
    AuxState aux;
    aux.directory = directory;
    aux.given = !directory.isEmpty();
    if (directory.isEmpty()) return aux;

    const auto urlMapPath = QDir(directory).filePath(QStringLiteral("url-to-local.json"));
    const auto urlRead = readBounded(urlMapPath, options.maxAuxMappingBytes);
    if (urlRead.exists) {
        aux.urlToLocalPresent = true;
        aux.urlToLocalPath = urlMapPath;
        if (!urlRead.ok) {
            aux.urlToLocalError = urlRead.error;
        } else {
            aux.urlToLocalSha1 = sha1Hex(urlRead.bytes);
            const auto document = QJsonDocument::fromJson(urlRead.bytes);
            if (!document.isObject()
                || !document.object().value(QStringLiteral("url_to_local")).isObject()) {
                aux.urlToLocalError = i18n::text("compat.check.aux.url_to_local_missing");
            } else {
                const auto map = document.object().value(QStringLiteral("url_to_local")).toObject();
                for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
                    if (it.value().isString()) aux.urlToLocal.insert(it.key(), it.value().toString());
                }
                aux.urlToLocalOk = true;
            }
        }
    } else {
        aux.urlToLocalError = urlRead.error;
    }

    const auto indexMapPath = QDir(directory).filePath(QStringLiteral("asset-index-map.json"));
    const auto indexRead = readBounded(indexMapPath, options.maxAuxMappingBytes);
    if (indexRead.exists) {
        aux.assetIndexMapPresent = true;
        aux.assetIndexMapPath = indexMapPath;
        if (!indexRead.ok) {
            aux.assetIndexMapError = indexRead.error;
        } else {
            aux.assetIndexMapSha1 = sha1Hex(indexRead.bytes);
            const auto document = QJsonDocument::fromJson(indexRead.bytes);
            if (!document.isObject()
                || !document.object().value(QStringLiteral("by_version")).isObject()) {
                aux.assetIndexMapError = i18n::text("compat.check.aux.asset_index_map_missing");
            } else {
                aux.assetIndexByVersion =
                    document.object().value(QStringLiteral("by_version")).toObject();
                aux.assetIndexMapOk = true;
            }
        }
    } else {
        aux.assetIndexMapError = indexRead.error;
    }

    const auto summaryPath = QDir(directory).filePath(QStringLiteral("java-runtimes-summary.json"));
    const auto summaryRead = readBounded(summaryPath, options.maxAuxMappingBytes);
    if (summaryRead.exists) {
        aux.javaSummaryPresent = true;
        aux.javaSummaryPath = summaryPath;
        if (!summaryRead.ok) {
            aux.javaSummaryError = summaryRead.error;
        } else {
            aux.javaSummarySha1 = sha1Hex(summaryRead.bytes);
            const auto document = QJsonDocument::fromJson(summaryRead.bytes);
            if (document.isObject()) {
                aux.javaSummaryOk = true;
                aux.javaSummaryAllJsonSha1 = document.object()
                                                 .value(QStringLiteral("all_json"))
                                                 .toObject()
                                                 .value(QStringLiteral("sha1"))
                                                 .toString();
            } else {
                aux.javaSummaryError = i18n::text("compat.check.aux.java_summary_not_object");
            }
        }
    } else {
        aux.javaSummaryError = summaryRead.error;
    }
    return aux;
}

void ensureJavaCatalog(AuxState *aux, const CompatCheckOptions &options)
{
    if (aux->javaLoaded) return;
    aux->javaLoaded = true;
    const auto javaUrl = javaRuntimesUrl();
    const auto mapped = aux->urlToLocal.value(javaUrl);
    const auto fallback = aux->directory.isEmpty()
        ? QString()
        : QDir(aux->directory).filePath(QStringLiteral("java/all.json"));
    const auto resolution = resolveMappedPath(mapped, QStringLiteral("url-to-local"),
                                              options.workspaceRoot, aux->directory, fallback,
                                              QStringLiteral("aux-dir"));
    aux->javaPath = resolution.path;
    if (!resolution.found) {
        aux->javaError = i18n::text("compat.check.aux.java_catalog_missing")
                             .arg(fallback.isEmpty() ? QStringLiteral("<aux-dir>/java/all.json")
                                                     : fallback);
        return;
    }
    aux->javaPresent = true;
    auto read = readBounded(resolution.path, options.maxJavaCatalogBytes);
    if (!read.ok) {
        aux->javaError = i18n::text("compat.check.aux.java_catalog_read_failed").arg(read.error);
        return;
    }
    aux->javaBytes = read.bytes.size();
    aux->javaBody = read.bytes;
    aux->javaSha1 = sha1Hex(read.bytes);
    aux->javaSha256 = sha256Hex(read.bytes);
    const auto document = QJsonDocument::fromJson(read.bytes);
    if (!document.isObject()) {
        aux->javaError = i18n::text("compat.check.aux.java_catalog_not_object")
                             .arg(resolution.path);
        return;
    }
    aux->javaRoot = document.object();
    aux->javaOk = true;
}

struct IndexResult {
    bool checked = false;
    bool declared = false;
    QString id;
    QString sha1;
    QString url;
    QString versionId;
    qint64 declaredSize = -1;
    qint64 declaredTotalSize = -1;
    QString localPath;
    QString mapSource;
    QStringList tried;
    bool present = false;
    bool sha1Ok = false;
    bool sizeOk = false;
    bool jsonOk = false;
    bool objectsOk = false;
    bool ok = false;
    qint64 actualBytes = -1;
    QString actualSha1;
    bool virtualLayout = false;
    bool mapToResources = false;
    QString layout = QStringLiteral("unknown");
    int objects = 0;
    qint64 objectsBytes = 0;
    int badObjects = 0;
    QJsonArray gaps;
};

IndexResult loadAssetIndex(const QJsonObject &declaration, const QString &versionId,
                           const AuxState &aux, const CompatCheckOptions &options,
                           QHash<QString, IndexResult> *cache)
{
    IndexResult result;
    result.checked = true;
    result.declared = true;
    result.id = declaration.value(QStringLiteral("id")).toString();
    result.sha1 = declaration.value(QStringLiteral("sha1")).toString();
    result.url = declaration.value(QStringLiteral("url")).toString();
    result.versionId = versionId;
    result.declaredSize = declaration.value(QStringLiteral("size")).toInteger(-1);
    result.declaredTotalSize = declaration.value(QStringLiteral("totalSize")).toInteger(-1);
    const auto cacheKey = result.sha1.isEmpty() ? result.url : result.sha1;
    if (cache && cache->contains(cacheKey)) {
        auto cached = cache->value(cacheKey);
        cached.versionId = versionId;
        return cached;
    }

    const auto mappedFromUrl = aux.urlToLocal.value(result.url);
    QString mapped = mappedFromUrl;
    QString mappedSource = QStringLiteral("url-to-local");
    if (mapped.isEmpty() && aux.assetIndexMapOk && !versionId.isEmpty()) {
        const auto known = aux.assetIndexByVersion.value(versionId).toObject();
        if (known.value(QStringLiteral("assetIndexSha1")).toString() == result.sha1
            && known.value(QStringLiteral("local_path")).isString()) {
            mapped = known.value(QStringLiteral("local_path")).toString();
            mappedSource = QStringLiteral("asset-index-map");
        }
    }
    const auto fallback = (!aux.directory.isEmpty() && !result.sha1.isEmpty())
        ? QDir(aux.directory).filePath(QStringLiteral("asset-indexes/") + result.sha1
                                       + QStringLiteral(".json"))
        : QString();
    const auto resolution = resolveMappedPath(mapped, mappedSource, options.workspaceRoot,
                                              aux.directory, fallback,
                                              QStringLiteral("aux-dir"));
    result.localPath = resolution.path;
    result.mapSource = resolution.source;
    result.tried = resolution.tried;

    const auto context = i18n::text("compat.check.asset.index_label")
                             .arg(versionId,
                                  result.id.isEmpty() ? i18n::text("compat.check.undeclared") : result.id,
                                  result.sha1.isEmpty() ? i18n::text("compat.check.undeclared") : result.sha1);
    if (!resolution.found) {
        result.gaps = appendReason(
            result.gaps, QStringLiteral("asset-index-missing"),
            i18n::text("compat.check.asset.file_missing")
                .arg(context,
                     result.url.isEmpty() ? i18n::text("compat.check.undeclared") : result.url,
                     resolution.tried.join(i18n::text("compat.check.list.separator_ideographic_comma"))));
        if (cache) cache->insert(cacheKey, result);
        return result;
    }
    result.present = true;
    auto read = readBounded(resolution.path, options.maxAssetIndexBytes);
    if (!read.ok) {
        result.gaps = appendReason(
            result.gaps, QStringLiteral("asset-index-unreadable"),
            i18n::text("compat.check.asset.unreadable").arg(context, read.error));
        if (cache) cache->insert(cacheKey, result);
        return result;
    }
    result.actualBytes = read.bytes.size();
    result.actualSha1 = sha1Hex(read.bytes);
    bool trusted = true;
    if (!result.sha1.isEmpty() && result.actualSha1.compare(result.sha1, Qt::CaseInsensitive) != 0) {
        trusted = false;
        result.gaps = appendReason(
            result.gaps, QStringLiteral("asset-index-sha1-mismatch"),
            i18n::text("compat.check.asset.sha1_mismatch")
                .arg(context, result.actualSha1, resolution.path, resolution.source));
        result.sha1Ok = false;
    } else {
        result.sha1Ok = !result.sha1.isEmpty();
    }
    if (result.declaredSize >= 0 && result.actualBytes != result.declaredSize) {
        trusted = false;
        result.gaps = appendReason(
            result.gaps, QStringLiteral("asset-index-size-mismatch"),
            i18n::text("compat.check.asset.size_mismatch")
                .arg(context)
                .arg(result.actualBytes)
                .arg(result.declaredSize)
                .arg(resolution.path));
        result.sizeOk = false;
    } else {
        result.sizeOk = result.declaredSize >= 0;
    }
    if (!trusted) {
        if (cache) cache->insert(cacheKey, result);
        return result;
    }
    const auto document = QJsonDocument::fromJson(read.bytes);
    if (!document.isObject()) {
        result.gaps = appendReason(result.gaps, QStringLiteral("asset-index-invalid-json"),
                                   i18n::text("compat.check.asset.not_json_object")
                                       .arg(context, resolution.path));
        if (cache) cache->insert(cacheKey, result);
        return result;
    }
    result.jsonOk = true;
    const auto root = document.object();
    result.virtualLayout = root.value(QStringLiteral("virtual")).toBool();
    result.mapToResources = root.value(QStringLiteral("map_to_resources")).toBool();
    if (result.virtualLayout && result.mapToResources) {
        result.gaps = appendReason(
            result.gaps, QStringLiteral("asset-index-layout-conflict"),
            i18n::text("compat.check.asset.layout_ambiguous")
                .arg(context));
    }
    const auto objectsValue = root.value(QStringLiteral("objects"));
    if (!objectsValue.isObject()) {
        result.gaps = appendReason(result.gaps, QStringLiteral("asset-index-objects-invalid"),
                                   i18n::text("compat.check.asset.missing_objects")
                                       .arg(context, resolution.path));
    } else {
        static const QRegularExpression hashPattern(QStringLiteral("^[a-f0-9]{40}$"));
        const auto objects = objectsValue.toObject();
        result.objects = objects.size();
        result.objectsBytes = 0;
        for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
            const auto entry = it.value().toObject();
            const auto hash = entry.value(QStringLiteral("hash")).toString();
            const auto size = entry.value(QStringLiteral("size")).toInteger(-1);
            if (!hashPattern.match(hash).hasMatch() || size < 0 || !entry.contains(QStringLiteral("size"))) {
                ++result.badObjects;
                continue;
            }
            result.objectsBytes += size;
        }
        if (result.badObjects > 0) {
            result.gaps = appendReason(
                result.gaps, QStringLiteral("asset-index-objects-invalid"),
                i18n::text("compat.check.asset.invalid_objects")
                    .arg(context)
                    .arg(result.badObjects)
                    .arg(resolution.path));
        } else {
            result.objectsOk = true;
        }
        if (result.declaredTotalSize >= 0 && result.badObjects == 0
            && result.objectsBytes != result.declaredTotalSize) {
            result.gaps = appendReason(
                result.gaps, QStringLiteral("asset-index-total-mismatch"),
                i18n::text("compat.check.asset.total_size_mismatch")
                    .arg(context)
                    .arg(result.objectsBytes)
                    .arg(result.declaredTotalSize)
                    .arg(resolution.path));
        }
    }
    if (result.virtualLayout) result.layout = QStringLiteral("virtual");
    else if (result.mapToResources) result.layout = QStringLiteral("map_to_resources");
    else if (result.gaps.isEmpty()) result.layout = QStringLiteral("modern");
    else result.layout = QStringLiteral("invalid");
    result.ok = result.gaps.isEmpty();
    if (cache) cache->insert(cacheKey, result);
    return result;
}

// ------------------------------ 组件与样例表 ------------------------------

struct ComponentDef {
    QString family;
    QString name;
    QString version;
    QString gameVersion;
    QString category;
    QString note;
};

QVector<ComponentDef> componentDefs()
{
    return {
        {QStringLiteral("fabric-loader"), QStringLiteral("Fabric Loader"),
         QStringLiteral("0.20.1"), QStringLiteral("1.20.1"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.fabric_loader.note")},
        {QStringLiteral("quilt-loader"), QStringLiteral("Quilt Loader"),
         QStringLiteral("0.24.0"), QStringLiteral("1.20.1"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.quilt_loader.note")},
        {QStringLiteral("forge"), QStringLiteral("Forge"), QStringLiteral("47.4.32"),
         QStringLiteral("1.20.1"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.forge.note")},
        {QStringLiteral("neoforge"), QStringLiteral("NeoForge"), QStringLiteral("47.1.106"),
         QStringLiteral("1.20.1"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.neoforge.note")},
        {QStringLiteral("liteloader"), QStringLiteral("LiteLoader"),
         QStringLiteral("1.12.2-SNAPSHOT"), QStringLiteral("1.12.2"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.liteloader_1_12_2.note")},
        {QStringLiteral("liteloader"), QStringLiteral("LiteLoader"), QStringLiteral("1.10.2"),
         QStringLiteral("1.10.2"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.liteloader_1_10_2.note")},
        {QStringLiteral("legacyfabric"), QStringLiteral("Legacy Fabric"),
         QStringLiteral("0.20.1"), QStringLiteral("1.12.2"), i18n::text("compat.check.category.mod_loader"),
         i18n::text("compat.check.component.legacy_fabric.note")},
        {QStringLiteral("optifine"), QStringLiteral("OptiFine"), QStringLiteral("HD_U_I6"),
         QStringLiteral("1.20.1"), i18n::text("compat.check.category.graphics"),
         i18n::text("compat.check.component.optifine.note")},
        {QStringLiteral("forge-optifine"), QStringLiteral("Forge + OptiFine"),
         QStringLiteral("47.2.18+HD_U_I6"), QStringLiteral("1.20.1"),
         i18n::text("compat.check.category.mod_loader_graphics"),
         i18n::text("compat.check.component.forge_optifine.note")},
    };
}

struct ExternalDef {
    QString version;
    QString category;
    QString note;
};

QVector<ExternalDef> externalDefs()
{
    return {
        {QStringLiteral("1.19_deep_dark_experimental_snapshot-1"),
         i18n::text("compat.check.category.external_zip"),
         i18n::text("compat.check.external.deep_dark.note")},
        {QStringLiteral("1_16_combat-6"), i18n::text("compat.check.category.external_zip"),
         i18n::text("compat.check.external.combat_test.note")},
    };
}

struct SampleDef {
    QString version;
    QString category;
    QString reason;
    bool external = false;
};

QVector<SampleDef> sampleDefs()
{
    return {
        {QStringLiteral("a1.2.6"), i18n::text("compat.check.sample.alpha.category"),
         i18n::text("compat.check.sample.alpha.reason"), false},
        {QStringLiteral("b1.7.3"), i18n::text("compat.check.sample.beta.category"),
         i18n::text("compat.check.sample.beta.reason"), false},
        {QStringLiteral("1.12.2"), i18n::text("compat.check.sample.legacy_release.category"),
         i18n::text("compat.check.sample.legacy_release.reason"), false},
        {QStringLiteral("1.6.4"), i18n::text("compat.check.sample.legacy_no_java.category"),
         i18n::text("compat.check.sample.legacy_no_java.reason"), false},
        {QStringLiteral("1.20.1"), i18n::text("compat.check.sample.modern_release.category"),
         i18n::text("compat.check.sample.modern_release.reason"), false},
        {QStringLiteral("26.4.1"), i18n::text("compat.check.sample.latest_release.category"),
         i18n::text("compat.check.sample.latest_release.reason"), false},
        {QStringLiteral("1.17.1"), i18n::text("compat.check.sample.java16_release.category"),
         i18n::text("compat.check.sample.java16_release.reason"), false},
        {QStringLiteral("1.21.11"), i18n::text("compat.check.sample.java21_release.category"),
         i18n::text("compat.check.sample.java21_release.reason"), false},
        {QStringLiteral("13w41a"), i18n::text("compat.check.sample.legacy_snapshot.category"),
         i18n::text("compat.check.sample.legacy_snapshot.reason"), false},
        {QStringLiteral("24w14potato"), i18n::text("compat.check.sample.modern_snapshot.category"),
         i18n::text("compat.check.sample.modern_snapshot.reason"), false},
        {QStringLiteral("3D Shareware v1.34"), i18n::text("compat.check.sample.special_space.category"),
         i18n::text("compat.check.sample.special_space.reason"), false},
        {QStringLiteral("1.14 Pre-Release 1"), i18n::text("compat.check.sample.special_space.category"),
         i18n::text("compat.check.sample.prerelease_space.reason"), false},
        {QStringLiteral("1.19_deep_dark_experimental_snapshot-1"),
         i18n::text("compat.check.sample.local_experimental.category"),
         i18n::text("compat.check.sample.local_experimental.reason"), true},
    };
}

QString pairKey(const QString &version, const QString &target)
{
    return version + QChar(0x1f) + target;
}

QJsonObject indexResultToJson(const IndexResult &index)
{
    QJsonObject object;
    object.insert(QStringLiteral("checked"), index.checked);
    object.insert(QStringLiteral("declared"), index.declared);
    if (!index.declared) return object;
    object.insert(QStringLiteral("id"), index.id);
    object.insert(QStringLiteral("sha1"), index.sha1);
    object.insert(QStringLiteral("declaredSize"), index.declaredSize);
    object.insert(QStringLiteral("declaredTotalSize"), index.declaredTotalSize);
    object.insert(QStringLiteral("url"), index.url);
    object.insert(QStringLiteral("localPath"), index.localPath);
    object.insert(QStringLiteral("mapSource"), index.mapSource);
    object.insert(QStringLiteral("present"), index.present);
    object.insert(QStringLiteral("verified"), index.ok);
    object.insert(QStringLiteral("sha1Ok"), index.sha1Ok);
    object.insert(QStringLiteral("sizeOk"), index.sizeOk);
    object.insert(QStringLiteral("actualBytes"), index.actualBytes);
    object.insert(QStringLiteral("actualSha1"), index.actualSha1);
    object.insert(QStringLiteral("layout"), index.layout);
    object.insert(QStringLiteral("virtual"), index.virtualLayout);
    object.insert(QStringLiteral("mapToResources"), index.mapToResources);
    object.insert(QStringLiteral("objects"), index.objects);
    object.insert(QStringLiteral("objectsBytes"), index.objectsBytes);
    object.insert(QStringLiteral("badObjects"), index.badObjects);
    object.insert(QStringLiteral("gaps"), index.gaps);
    return object;
}

} // namespace

// ------------------------------ 目标与证据 API ------------------------------

QVector<CompatTarget> compatTargets()
{
    static const QVector<CompatTarget> all = {
        {QStringLiteral("windows-amd64"), QStringLiteral("windows"), QStringLiteral("windows"),
         QStringLiteral("amd64"), QStringLiteral("x86_64"), QStringLiteral("Windows AMD64")},
        {QStringLiteral("windows-arm64"), QStringLiteral("windows"), QStringLiteral("windows"),
         QStringLiteral("arm64"), QStringLiteral("arm64"), QStringLiteral("Windows ARM64")},
        {QStringLiteral("linux-amd64"), QStringLiteral("linux"), QStringLiteral("linux"),
         QStringLiteral("amd64"), QStringLiteral("x86_64"), QStringLiteral("Linux AMD64")},
        {QStringLiteral("linux-arm64"), QStringLiteral("linux"), QStringLiteral("linux"),
         QStringLiteral("arm64"), QStringLiteral("arm64"), QStringLiteral("Linux ARM64")},
        {QStringLiteral("macos-amd64"), QStringLiteral("macos"), QStringLiteral("osx"),
         QStringLiteral("amd64"), QStringLiteral("x86_64"), QStringLiteral("macOS AMD64")},
        {QStringLiteral("macos-arm64"), QStringLiteral("macos"), QStringLiteral("osx"),
         QStringLiteral("arm64"), QStringLiteral("arm64"), QStringLiteral("macOS ARM64")},
    };
    return all;
}

QString compatTargetId(const QString &platform, const QString &architecture)
{
    const auto wantedPlatform = normalizedPlatformName(platform);
    const auto wantedArch = architecture.trimmed().toLower();
    const auto arch = wantedArch == QStringLiteral("amd64") || wantedArch == QStringLiteral("x86_64")
            || wantedArch == QStringLiteral("x64")
        ? QStringLiteral("amd64")
        : (wantedArch == QStringLiteral("arm64") || wantedArch == QStringLiteral("aarch64")
               ? QStringLiteral("arm64")
               : wantedArch);
    for (const auto &target : compatTargets()) {
        if (target.platform == wantedPlatform && target.architecture == arch) return target.id;
    }
    return {};
}

QString compatEvidenceKey(const CompatEvidenceRecord &record)
{
    if (record.javaMajor <= 0 || record.javaComponent.isEmpty()) return {};
    const auto java = QStringLiteral("java:%1:%2").arg(record.javaMajor).arg(record.javaComponent);
    if (record.kind == kKindVanilla) {
        if (record.version.isEmpty() || record.target.isEmpty()
            || record.gameArchitecture.isEmpty() || record.runtimeMode.isEmpty())
            return {};
        return QStringLiteral("vanilla:%1|%2|%3|%4|%5")
            .arg(record.version, record.target, record.gameArchitecture, record.runtimeMode, java);
    }
    if (record.kind == kKindComponent) {
        if (record.version.isEmpty() || record.componentFamily.isEmpty()
            || record.componentVersion.isEmpty() || record.target.isEmpty()
            || record.gameArchitecture.isEmpty() || record.runtimeMode.isEmpty())
            return {};
        return QStringLiteral("component:%1:%2|%3|%4|%5|%6|%7")
            .arg(record.componentFamily, record.componentVersion, record.version, record.target,
                 record.gameArchitecture, record.runtimeMode, java);
    }
    if (record.kind == kKindExternal) {
        if (record.version.isEmpty() || record.target.isEmpty()
            || record.gameArchitecture.isEmpty() || record.runtimeMode.isEmpty())
            return {};
        return QStringLiteral("catalog-external:%1|%2|%3|%4|%5")
            .arg(record.version, record.target, record.gameArchitecture, record.runtimeMode,
                 java);
    }
    return {};
}

QString CompatEvidenceRecord::key() const
{
    return compatEvidenceKey(*this);
}

QJsonObject CompatEvidenceRecord::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("kind"), kind);
    object.insert(QStringLiteral("version"), version);
    if (kind == kKindComponent) {
        QJsonObject component;
        component.insert(QStringLiteral("family"), componentFamily);
        component.insert(QStringLiteral("name"), componentName);
        component.insert(QStringLiteral("version"), componentVersion);
        object.insert(QStringLiteral("component"), component);
    }
    object.insert(QStringLiteral("target"), target);
    object.insert(QStringLiteral("platform"), platform);
    object.insert(QStringLiteral("architecture"), architecture);
    object.insert(QStringLiteral("gameArchitecture"), gameArchitecture);
    object.insert(QStringLiteral("runtimeMode"), runtimeMode);
    QJsonObject java;
    java.insert(QStringLiteral("major"), javaMajor);
    java.insert(QStringLiteral("component"), javaComponent);
    object.insert(QStringLiteral("java"), java);
    object.insert(QStringLiteral("status"), status);
    if (!updatedAt.isEmpty()) object.insert(QStringLiteral("updatedAt"), updatedAt);
    if (!note.isEmpty()) object.insert(QStringLiteral("note"), note);

    QJsonObject evidenceObject;
    evidenceObject.insert(QStringLiteral("sourceMode"), evidence.sourceMode);
    evidenceObject.insert(QStringLiteral("javaVersion"), evidence.javaVersion);
    evidenceObject.insert(QStringLiteral("javaComponent"),
                          evidence.javaComponent.isEmpty() ? javaComponent
                                                           : evidence.javaComponent);
    evidenceObject.insert(QStringLiteral("build"), evidence.build);
    evidenceObject.insert(QStringLiteral("date"), evidence.date);
    evidenceObject.insert(QStringLiteral("report"), evidence.report);
    evidenceObject.insert(QStringLiteral("artifacts"), evidence.artifacts);
    evidenceObject.insert(QStringLiteral("observation"), evidence.observation);
    evidenceObject.insert(QStringLiteral("interactive"), evidence.interactive);
    evidenceObject.insert(QStringLiteral("limitation"), evidence.limitation);
    evidenceObject.insert(QStringLiteral("alternative"), evidence.alternative);
    object.insert(QStringLiteral("evidence"), evidenceObject);
    return object;
}

bool CompatEvidenceRecord::fromJson(const QJsonObject &object, CompatEvidenceRecord *record,
                                    QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    *record = CompatEvidenceRecord{};
    const auto kind = object.value(QStringLiteral("kind")).toString();
    if (kind != kKindVanilla && kind != kKindComponent && kind != kKindExternal)
        return fail(i18n::text("compat.record.kind_invalid")
                        .arg(kind.isEmpty() ? i18n::text("compat.check.empty_value") : kind));
    record->kind = kind;
    record->version = object.value(QStringLiteral("version")).toString();
    if (record->version.isEmpty()) return fail(i18n::text("compat.record.missing_version"));
    const auto targetId = object.value(QStringLiteral("target")).toString();
    const auto target = findTarget(targetId);
    if (!target)
        return fail(i18n::text("compat.record.unknown_target")
                        .arg(targetId.isEmpty() ? i18n::text("compat.check.empty_value") : targetId));
    record->target = targetId;
    record->platform = normalizedPlatformName(object.value(QStringLiteral("platform")).toString());
    if (record->platform != target->platform)
        return fail(i18n::text("compat.record.platform_mismatch")
                        .arg(record->platform.isEmpty() ? i18n::text("compat.check.empty_value") : record->platform,
                             targetId, target->platform));
    record->architecture = object.value(QStringLiteral("architecture")).toString().trimmed().toLower();
    if (record->architecture != target->architecture)
        return fail(i18n::text("compat.record.architecture_mismatch")
                        .arg(record->architecture.isEmpty() ? i18n::text("compat.check.empty_value")
                                                            : record->architecture,
                             targetId, target->architecture));
    record->gameArchitecture = mcmeta::architecture(
        object.value(QStringLiteral("gameArchitecture")).toString());
    if (record->gameArchitecture.isEmpty())
        return fail(i18n::text("compat.record.invalid_game_architecture"));
    record->runtimeMode = object.value(QStringLiteral("runtimeMode")).toString();
    if (record->runtimeMode != kRuntimeNative && record->runtimeMode != kRuntimeCompatible
        && record->runtimeMode != kRuntimeTranslated)
        return fail(i18n::text("compat.record.runtime_mode_invalid")
                        .arg(record->runtimeMode.isEmpty() ? i18n::text("compat.check.empty_value")
                                                           : record->runtimeMode));
    if (record->runtimeMode == kRuntimeTranslated) {
        if (target->architecture != QStringLiteral("arm64"))
            return fail(i18n::text("compat.record.translated_requires_arm64_target")
                            .arg(targetId));
        if (record->gameArchitecture != QStringLiteral("x86_64"))
            return fail(i18n::text("compat.record.translated_requires_x86_64")
                            .arg(record->gameArchitecture));
    } else if (record->gameArchitecture != target->hostArchitecture) {
        return fail(i18n::text("compat.record.runtime_architecture_mismatch")
                        .arg(record->runtimeMode, target->hostArchitecture,
                             record->gameArchitecture));
    }

    const auto java = object.value(QStringLiteral("java")).toObject();
    record->javaMajor = java.value(QStringLiteral("major")).toInt(-1);
    record->javaComponent = java.value(QStringLiteral("component")).toString();
    if (record->javaMajor <= 0)
        return fail(i18n::text("compat.record.invalid_java_major"));
    if (record->javaComponent.isEmpty())
        return fail(i18n::text("compat.record.missing_java_component"));

    if (kind == kKindComponent) {
        const auto component = object.value(QStringLiteral("component")).toObject();
        record->componentFamily = component.value(QStringLiteral("family")).toString();
        record->componentName = component.value(QStringLiteral("name")).toString();
        record->componentVersion = component.value(QStringLiteral("version")).toString();
        if (record->componentFamily.isEmpty() || record->componentName.isEmpty()
            || record->componentVersion.isEmpty())
            return fail(i18n::text("compat.record.missing_component_fields"));
    }

    record->status = object.value(QStringLiteral("status")).toString();
    if (record->status != kStatusVerified && record->status != kStatusLimitation
        && record->status != kStatusPending)
        return fail(i18n::text("compat.record.status_invalid")
                        .arg(record->status.isEmpty() ? i18n::text("compat.check.empty_value") : record->status));
    record->updatedAt = object.value(QStringLiteral("updatedAt")).toString();
    record->note = object.value(QStringLiteral("note")).toString();

    const auto evidenceValue = object.value(QStringLiteral("evidence"));
    const auto evidence = evidenceValue.toObject();
    record->evidence.sourceMode = evidence.value(QStringLiteral("sourceMode")).toString();
    record->evidence.javaVersion = evidence.value(QStringLiteral("javaVersion")).toString();
    record->evidence.javaComponent = evidence.value(QStringLiteral("javaComponent")).toString();
    record->evidence.build = evidence.value(QStringLiteral("build")).toString();
    record->evidence.date = evidence.value(QStringLiteral("date")).toString();
    record->evidence.report = evidence.value(QStringLiteral("report")).toString();
    record->evidence.artifacts = evidence.value(QStringLiteral("artifacts")).toString();
    record->evidence.observation = evidence.value(QStringLiteral("observation")).toString();
    record->evidence.interactive = evidence.value(QStringLiteral("interactive")).toBool(false);
    record->evidence.limitation = evidence.value(QStringLiteral("limitation")).toString();
    record->evidence.alternative = evidence.value(QStringLiteral("alternative")).toString();
    if (record->evidence.javaComponent.isEmpty())
        record->evidence.javaComponent = record->javaComponent;

    if (record->status == kStatusVerified) {
        if (!evidenceValue.isObject())
            return fail(i18n::text("compat.record.verified_requires_evidence"));
        if (!record->evidence.interactive)
            return fail(i18n::text("compat.record.verified_requires_interactive"));
        if (record->evidence.report.isEmpty())
            return fail(i18n::text("compat.record.verified_requires_report"));
        if (record->evidence.sourceMode.isEmpty())
            return fail(i18n::text("compat.record.verified_requires_source_mode"));
        if (record->evidence.javaVersion.isEmpty())
            return fail(i18n::text("compat.record.verified_requires_java_version"));
        if (record->evidence.observation.isEmpty())
            return fail(i18n::text("compat.record.verified_requires_observation"));
        if ((kind == kKindComponent || kind == kKindExternal) && record->evidence.build.isEmpty())
            return fail(i18n::text("compat.record.verified_requires_build"));
    } else if (record->status == kStatusLimitation) {
        if (!evidenceValue.isObject() || record->evidence.limitation.isEmpty()
            || record->evidence.alternative.isEmpty())
            return fail(i18n::text("compat.record.limitation_requires_details"));
    }

    if (record->key().isEmpty())
        return fail(i18n::text("compat.record.incomplete_key"));
    return true;
}

CompatRecordResult recordCompatResult(const QString &ledgerPath, const QJsonObject &record,
                                      const CompatRecordOptions &options)
{
    CompatRecordResult result;
    if (ledgerPath.isEmpty()) {
        result.error = i18n::text("compat.record.ledger_path_empty");
        return result;
    }
    Ledger ledger = loadLedger(ledgerPath, 8 * 1024 * 1024);
    if (!ledger.ok) {
        result.error = ledger.error;
        return result;
    }
    CompatEvidenceRecord incoming;
    QString parseError;
    if (!CompatEvidenceRecord::fromJson(record, &incoming, &parseError)) {
        result.error = i18n::text("compat.record.invalid_record").arg(parseError);
        return result;
    }
    const auto key = incoming.key();
    result.key = key;
    incoming.updatedAt = options.now.isEmpty() ? isoNow() : options.now;

    auto normalized = [](const CompatEvidenceRecord &value) {
        QJsonObject object = value.toJson();
        object.remove(QStringLiteral("updatedAt"));
        return object;
    };
    if (ledger.byKey.contains(key)) {
        const int index = ledger.byKey.value(key);
        const auto &existing = ledger.records.at(index);
        if (normalized(existing) == normalized(incoming)) {
            result.ok = true;
            result.changed = false;
            result.replaced = false;
            result.recordCount = ledger.records.size();
            result.record = existing.toJson();
            return result;
        }
        if (!options.replace) {
            result.error = i18n::text("compat.record.conflict_replace_required")
                               .arg(key);
            return result;
        }
        ledger.records[index] = incoming;
        result.replaced = true;
        result.changed = true;
    } else {
        ledger.records.append(incoming);
        result.changed = true;
    }
    std::sort(ledger.records.begin(), ledger.records.end(),
              [](const CompatEvidenceRecord &left, const CompatEvidenceRecord &right) {
                  return left.key() < right.key();
              });
    QString writeError;
    if (!writeLedger(ledgerPath, ledger.exists ? ledger.root : QJsonObject{}, ledger.records,
                     &writeError)) {
        result.error = writeError;
        return result;
    }
    result.ok = true;
    result.recordCount = ledger.records.size();
    result.record = incoming.toJson();
    return result;
}

QStringList compatComponentFamilies()
{
    QStringList families;
    for (const auto &definition : componentDefs()) {
        if (!families.contains(definition.family)) families << definition.family;
    }
    return families;
}

// -------------------------------- 检查主体 --------------------------------

namespace {

struct VersionFacts {
    ManifestEntry entry;
    bool metadataTrusted = false;
    bool metadataIdMatch = true;
    QString metadataPath;
    qint64 metadataBytes = -1;
    QString metadataSha1Actual;
    QJsonObject metadata;
    QJsonArray metadataGaps;
    QJsonArray versionGaps; // 适用于该版本全部目标的输入缺失
    QJsonObject downloadItemsFacet;
    bool indexDeclared = false;
    IndexResult index;
    bool indexChecked = false;

    QString argumentStyle = QStringLiteral("missing");
    QString mainClass;
    bool legacyPre16 = false;
    QString legacyArgumentsString;
    QJsonArray modernGameArguments;
    QJsonArray modernJvmArguments;

    int javaMajor = 0;
    QString javaComponent;
    bool javaDeclared = false;
    bool javaFallback = false;
    QString javaBasis;
    QString javaFallbackBasis;
};

// 规则匹配的公共实现，供依赖库之外的本模块使用（与 launch.cpp / gameruntime 一致）。
QString javaPlatformErrorText(const QString &platform, const QString &architecture)
{
    return i18n::text("compat.check.java.official_unavailable").arg(platform, architecture);
}

void appendJsonArray(QJsonArray *target, const QJsonArray &source)
{
    for (const auto &value : source) target->append(value);
}

void addUniqueReason(QJsonArray *array, const QString &code, const QString &detail,
                     const QString &alternative = {})
{
    for (const auto &value : *array) {
        const auto object = value.toObject();
        if (object.value(QStringLiteral("code")).toString() == code
            && object.value(QStringLiteral("detail")).toString() == detail)
            return;
    }
    array->append(reason(code, detail, alternative));
}

// 与 gameruntime 的分类器解析和规则判定保持同一语义，用于区分“目标平台确实缺少该
// 架构的原生库”和“版本描述只在其它平台声明了 natives / 使用无法识别架构的分类器名”。
// 后者不能直接判为已知不兼容：可能是该平台不需要原生库，也可能是库选择规则需要收敛。
struct LocalClassifierTag {
    QString platform;
    QString architecture;
    bool recognizedArch = false;
};

QString localNormalizedArchToken(QString value)
{
    value = value.toLower();
    if (value == QStringLiteral("arm64") || value == QStringLiteral("aarch_64")
        || value == QStringLiteral("aarch64") || value == QStringLiteral("arm8"))
        return QStringLiteral("arm64");
    if (value == QStringLiteral("x86_64") || value == QStringLiteral("x64")
        || value == QStringLiteral("amd64") || value == QStringLiteral("64"))
        return QStringLiteral("x86_64");
    if (value == QStringLiteral("x86") || value == QStringLiteral("i386")
        || value == QStringLiteral("i686") || value == QStringLiteral("32"))
        return QStringLiteral("x86");
    return {};
}

LocalClassifierTag localParseClassifier(QString classifier)
{
    static const QHash<QString, QString> platforms{
        {QStringLiteral("linux"), QStringLiteral("linux")},
        {QStringLiteral("windows"), QStringLiteral("windows")},
        {QStringLiteral("macos"), QStringLiteral("osx")},
        {QStringLiteral("osx"), QStringLiteral("osx")},
        {QStringLiteral("mac"), QStringLiteral("osx")},
        {QStringLiteral("darwin"), QStringLiteral("osx")}};
    classifier = classifier.toLower();
    if (classifier.startsWith(QStringLiteral("natives-"))) classifier.remove(0, 8);
    LocalClassifierTag tag;
    if (classifier.isEmpty()) return tag;
    const auto first = classifier.section('-', 0, 0);
    if (platforms.contains(first)) {
        tag.platform = platforms.value(first);
        const auto rest = classifier.section('-', 1);
        if (rest.isEmpty()) {
            // natives-linux / natives-macos 不带架构：既是各平台默认的 x86_64 产物，
            // 也保留 recognizedArch=false 供“未知后缀”分类使用。
            tag.architecture = QStringLiteral("x86_64");
            tag.recognizedArch = true;
        } else {
            tag.architecture = localNormalizedArchToken(rest);
            tag.recognizedArch = !tag.architecture.isEmpty();
        }
        return tag;
    }
    const auto bare = localNormalizedArchToken(classifier);
    if (!bare.isEmpty()) {
        tag.architecture = bare;
        tag.recognizedArch = true;
        return tag;
    }
    return tag;
}

bool localRulesAllowPlatform(const QJsonObject &library, const CompatTarget &target)
{
    if (!library.contains(QStringLiteral("rules"))) return true;
    bool allowed = false;
    for (const auto &value : library.value(QStringLiteral("rules")).toArray()) {
        const auto rule = value.toObject();
        const auto os = rule.value(QStringLiteral("os")).toObject();
        if (os.contains(QStringLiteral("name"))) {
            QString name = os.value(QStringLiteral("name")).toString().trimmed().toLower();
            if (name == QStringLiteral("mac") || name == QStringLiteral("macos")
                || name == QStringLiteral("darwin"))
                name = QStringLiteral("osx");
            if (name != target.metadataPlatform) continue;
        }
        if (rule.contains(QStringLiteral("features"))) continue;
        allowed = rule.value(QStringLiteral("action")).toString() == QStringLiteral("allow");
    }
    return allowed;
}

struct NativeCoverage {
    QStringList concrete;   // 目标平台有原生声明，但没有目标架构产物
    QStringList undeclared; // 目标平台没有任何该库族的原生声明
    QStringList unknown;    // 目标平台有原生声明但分类器架构后缀无法识别（例如 patch）
};

NativeCoverage classifyMissingNativeCoverage(const QJsonObject &metadata,
                                             const CompatTarget &target,
                                             const QStringList &missingFamilies)
{
    NativeCoverage coverage;
    if (missingFamilies.isEmpty()) return coverage;
    const QSet<QString> wanted(missingFamilies.cbegin(), missingFamilies.cend());
    QHash<QString, bool> concrete;
    QHash<QString, bool> unknown;
    const auto libraries = metadata.value(QStringLiteral("libraries")).toArray();
    for (const auto &value : libraries) {
        const auto library = value.toObject();
        const auto name = library.value(QStringLiteral("name")).toString();
        const auto parts = name.split(':');
        if (parts.size() < 3) continue;
        const auto family = parts.mid(0, 3).join(':');
        if (!wanted.contains(family)) continue;

        const auto nativesMap = library.value(QStringLiteral("natives")).toObject();
        QString classifier;
        bool oldStyle = false;
        if (!nativesMap.isEmpty()) {
            if (!localRulesAllowPlatform(library, target)) continue;
            const auto mapped = nativesMap.value(target.metadataPlatform).toString();
            if (mapped.isEmpty()) continue;
            classifier = mapped;
            oldStyle = true;
        } else if (parts.size() > 3) {
            classifier = parts.mid(3).join(':');
        } else {
            continue;
        }
        QString tagText = classifier;
        if (tagText.startsWith(QStringLiteral("natives-"))) {
            tagText.remove(0, 8);
            // 现代 natives 分类器必须由规则允许目标平台才会被使用。
            if (!localRulesAllowPlatform(library, target)) continue;
        } else {
            // 架构专用 Java 库（例如 netty epoll）：平台由 rules 与分类器前缀共同限定。
            if (!localRulesAllowPlatform(library, target)) continue;
        }
        const auto first = tagText.section('-', 0, 0).toLower();
        static const QSet<QString> platformTokens{
            QStringLiteral("linux"), QStringLiteral("windows"), QStringLiteral("macos"),
            QStringLiteral("osx"), QStringLiteral("mac"), QStringLiteral("darwin")};
        if (platformTokens.contains(first)) {
            const auto parsed = localParseClassifier(tagText);
            if (!parsed.platform.isEmpty() && parsed.platform != target.metadataPlatform) continue;
            if (oldStyle && tagText.contains(QStringLiteral("${arch}"))) {
                // 占位符展开失败的目标架构（arm64/x86）没有官方旧式分类器。
                concrete[family] = true;
                continue;
            }
            if (!parsed.recognizedArch) {
                unknown[family] = true;
                continue;
            }
            if (parsed.architecture != target.hostArchitecture) concrete[family] = true;
        } else {
            const auto bare = localNormalizedArchToken(tagText);
            if (!bare.isEmpty()) {
                if (bare != target.hostArchitecture) concrete[family] = true;
            } else if (oldStyle && tagText.contains(QStringLiteral("${arch}"))) {
                concrete[family] = true;
            }
        }
    }
    for (const auto &family : missingFamilies) {
        if (unknown.value(family)) coverage.unknown << family;
        else if (concrete.value(family)) coverage.concrete << family;
        else coverage.undeclared << family;
    }
    coverage.concrete.sort();
    coverage.undeclared.sort();
    coverage.unknown.sort();
    return coverage;
}

struct TargetEvaluation {
    QJsonObject libraries;
    QJsonObject arguments;
    QJsonArray targetGaps;
    QJsonArray pendingReasons;
    QJsonArray limitations;
    QStringList notes;
    QString runtimeMode = kRuntimeUnavailable;
    bool runtimeUsable = false;
    bool translationUnconfirmed = false;
    bool concreteMissing = false;
    bool ambiguousMissing = false;
    bool compatibleNative = false;
    bool translated = false;
    QString gameArchitecture;
    int gameArgumentValues = 0;
};

TargetEvaluation evaluateTarget(const VersionFacts &facts, const CompatTarget &target)
{
    TargetEvaluation evaluation;
    const auto caps = platformCapabilities(target.metadataPlatform, target.hostArchitecture);
    const auto fallbacks = verifiedNativeFallbacks(target.metadataPlatform, target.hostArchitecture);
    const auto runtimePlan = planGameRuntime(facts.metadata, caps, fallbacks);
    const auto &selection = runtimePlan.libraries;

    QStringList compatibleFamilies;
    for (const auto &entry : selection.libraries) {
        if (entry.fallback && !compatibleFamilies.contains(entry.family))
            compatibleFamilies << entry.family;
    }
    // comes from 的 selectLibraries 在 QHash 遍历中追加兼容库；这里排序并重建说明，
    // 使相同输入在不同进程得到字节级一致的报告（可重放）。
    compatibleFamilies.sort();
    QJsonObject libraries;
    libraries.insert(QStringLiteral("checked"), true);
    libraries.insert(QStringLiteral("declared"),
                     facts.metadata.value(QStringLiteral("libraries")).toArray().size());
    libraries.insert(QStringLiteral("selected"), selection.libraries.size());
    int nativeCount = 0;
    for (const auto &entry : selection.libraries) {
        if (entry.native) ++nativeCount;
    }
    libraries.insert(QStringLiteral("nativeSelected"), nativeCount);
    libraries.insert(QStringLiteral("compatibleNative"), stringsToJson(compatibleFamilies));
    libraries.insert(QStringLiteral("compatibleNativeCount"), compatibleFamilies.size());
    libraries.insert(QStringLiteral("missingFamilies"), stringsToJson(selection.missingFamilies));
    libraries.insert(QStringLiteral("problems"), stringsToJson(selection.problems));
    libraries.insert(QStringLiteral("runtimeChoice"), gameRuntimeChoiceName(runtimePlan.choice));
    const auto coverage =
        classifyMissingNativeCoverage(facts.metadata, target, selection.missingFamilies);
    evaluation.concreteMissing = !coverage.concrete.isEmpty();
    evaluation.ambiguousMissing = !coverage.undeclared.isEmpty() || !coverage.unknown.isEmpty();
    QJsonObject missingClassification;
    missingClassification.insert(QStringLiteral("concreteArchMismatch"),
                                 stringsToJson(coverage.concrete));
    missingClassification.insert(QStringLiteral("undeclaredForPlatform"),
                                 stringsToJson(coverage.undeclared));
    missingClassification.insert(QStringLiteral("unknownArchClassifier"),
                                 stringsToJson(coverage.unknown));
    libraries.insert(QStringLiteral("missingClassification"), missingClassification);
    libraries.insert(QStringLiteral("coverageAmbiguous"), evaluation.ambiguousMissing);
    evaluation.libraries = libraries;

    evaluation.runtimeUsable = runtimePlan.usable();
    evaluation.runtimeMode = runtimePlan.choice == GameRuntimeChoice::Native
        ? kRuntimeNative
        : runtimePlan.choice == GameRuntimeChoice::CompatibleNative
            ? kRuntimeCompatible
            : runtimePlan.choice == GameRuntimeChoice::Translated ? kRuntimeTranslated
                                                                  : kRuntimeUnavailable;
    evaluation.translated = runtimePlan.translated;
    evaluation.compatibleNative = runtimePlan.choice == GameRuntimeChoice::CompatibleNative;
    evaluation.gameArchitecture =
        runtimePlan.usable() ? runtimePlan.gameArchitecture : target.hostArchitecture;

    // gameruntime 在 CompatibleNative 下只返回一条兼容库说明，其库族顺序来自 QHash 遍历；
    // 这里不复制该说明，改用排序后的族重建，且不按说明文字筛选，避免本地化译文影响判定。
    if (runtimePlan.choice == GameRuntimeChoice::CompatibleNative) {
        evaluation.notes << i18n::text("compat.check.runtime.compatible_native_note")
                                 .arg(target.hostArchitecture,
                                      compatibleFamilies.join(i18n::text("compat.check.list.separator_ideographic_comma")));
    } else {
        for (const auto &note : runtimePlan.notes) {
            if (!evaluation.notes.contains(note)) evaluation.notes << note;
        }
    }
    for (const auto &problem : selection.problems)
        evaluation.targetGaps = appendReason(
            evaluation.targetGaps, QStringLiteral("library-declaration-invalid"),
            i18n::text("compat.check.library.declaration_problem").arg(problem));

    if (!runtimePlan.usable()) {
        const bool arm64 = target.architecture == QStringLiteral("arm64");
        const auto missing = selection.missingFamilies;
        // 仅“目标平台没有任何原生声明”或“分类器架构后缀无法识别”时先按待验证处理：
        // 这可能是该平台本就不需要原生库，也可能是统一库选择规则需要收敛，不能直接
        // 当成已知不兼容（尤其 Windows/macOS 与 ARM64 组合）。
        if (evaluation.ambiguousMissing) {
            QStringList parts;
            if (!coverage.unknown.isEmpty())
                parts << i18n::text("compat.check.library.unknown_arch_classifier")
                             .arg(coverage.unknown.join(i18n::text("compat.check.list.separator_ideographic_comma")));
            if (!coverage.undeclared.isEmpty())
                parts << i18n::text("compat.check.library.other_platform_natives")
                             .arg(coverage.undeclared.join(i18n::text("compat.check.list.separator_ideographic_comma")));
            evaluation.pendingReasons = appendReason(
                evaluation.pendingReasons, QStringLiteral("native-coverage-ambiguous"),
                i18n::text("compat.check.library.required_but_undeclared")
                    .arg(target.id, parts.join(i18n::text("compat.check.list.separator_semicolon"))),
                i18n::text("compat.check.library.required_but_undeclared_alternative"));
        }
        const bool translationUnknown =
            arm64 && caps.translation == TranslationSupport::Unknown && evaluation.concreteMissing;
        evaluation.translationUnconfirmed = translationUnknown;
        if (translationUnknown) {
            evaluation.pendingReasons = appendReason(
                evaluation.pendingReasons, QStringLiteral("translation-unconfirmed"),
                i18n::text("compat.check.runtime.missing_natives_translation_hint")
                    .arg(target.hostArchitecture,
                         coverage.concrete.join(i18n::text("compat.check.list.separator_ideographic_comma"))));
        }
        if (evaluation.concreteMissing && !translationUnknown) {
            const auto alternative =
                arm64
                    ? i18n::text("compat.check.runtime.missing_natives_alternative")
                          .arg(target.metadataPlatform)
                    : i18n::text("compat.check.runtime.missing_declared_natives_alternative")
                          .arg(target.metadataPlatform, target.hostArchitecture);
            evaluation.limitations = appendReason(
                evaluation.limitations, QStringLiteral("native-libraries-missing"),
                i18n::text("compat.check.runtime.declared_but_no_artifact")
                    .arg(target.metadataPlatform, target.hostArchitecture,
                         coverage.concrete.join(i18n::text("compat.check.list.separator_ideographic_comma"))),
                alternative);
            if (arm64 && caps.translation == TranslationSupport::Unsupported) {
                evaluation.limitations = appendReason(
                    evaluation.limitations, QStringLiteral("translation-unsupported"),
                    caps.translationDetail,
                    i18n::text("compat.check.runtime.linux_arm64_no_translation_alternative"));
            }
        } else if (!evaluation.ambiguousMissing && !translationUnknown) {
            // 理论兜底：原生库族没有缺失但仍无可用运行架构。
            evaluation.limitations = appendReason(
                evaluation.limitations, QStringLiteral("native-libraries-missing"),
                runtimePlan.missing.join(i18n::text("compat.check.list.separator_semicolon")),
                i18n::text("compat.check.runtime.unavailable_alternative"));
        }
    }

    // 现代/旧版启动参数按目标平台与游戏运行架构求值。
    QJsonObject arguments;
    arguments.insert(QStringLiteral("checked"), true);
    arguments.insert(QStringLiteral("style"), facts.argumentStyle);
    arguments.insert(QStringLiteral("mainClass"), facts.mainClass);
    arguments.insert(QStringLiteral("pre16Assets"), facts.legacyPre16);
    int featureRules = 0;
    QStringList placeholders;
    if (facts.argumentStyle == QStringLiteral("arguments")) {
        int gameValues = 0;
        int jvmValues = 0;
        int excludedGame = 0;
        int excludedJvm = 0;
        auto collect = [&](const QJsonArray &array, int *values, int *excluded) {
            for (const auto &item : array) {
                if (item.isString()) {
                    ++(*values);
                    for (const auto &name : placeholdersIn(item.toString())) {
                        if (!placeholders.contains(name)) placeholders << name;
                    }
                    continue;
                }
                if (!item.isObject()) continue;
                const auto entry = item.toObject();
                if (!argumentRuleAllows(entry, target, evaluation.gameArchitecture,
                                        &featureRules)) {
                    ++(*excluded);
                    continue;
                }
                for (const auto &value : flattenedValues(entry.value(QStringLiteral("value")))) {
                    ++(*values);
                    for (const auto &name : placeholdersIn(value)) {
                        if (!placeholders.contains(name)) placeholders << name;
                    }
                }
            }
        };
        collect(facts.modernGameArguments, &gameValues, &excludedGame);
        collect(facts.modernJvmArguments, &jvmValues, &excludedJvm);
        evaluation.gameArgumentValues = gameValues;
        arguments.insert(QStringLiteral("gameArgumentsForTarget"), gameValues);
        arguments.insert(QStringLiteral("jvmArgumentsForTarget"), jvmValues);
        arguments.insert(QStringLiteral("excludedGameEntries"), excludedGame);
        arguments.insert(QStringLiteral("excludedJvmEntries"), excludedJvm);
        arguments.insert(QStringLiteral("featureRules"), featureRules);
        arguments.insert(QStringLiteral("placeholders"), stringsToJson(placeholders));
        QStringList unknown;
        for (const auto &name : placeholders) {
            if (!knownLaunchPlaceholders().contains(name)) unknown << name;
        }
        unknown.sort();
        arguments.insert(QStringLiteral("unknownPlaceholders"), stringsToJson(unknown));
        if (gameValues == 0) {
            evaluation.targetGaps = appendReason(
                evaluation.targetGaps, QStringLiteral("launch-arguments-no-platform-values"),
                i18n::text("compat.check.arguments.no_modern_values")
                    .arg(target.metadataPlatform, evaluation.gameArchitecture));
        }
    } else if (facts.argumentStyle == QStringLiteral("minecraftArguments")) {
        const auto parts = legacy::splitArguments(facts.legacyArgumentsString);
        evaluation.gameArgumentValues = parts.size();
        arguments.insert(QStringLiteral("gameArgumentsForTarget"), parts.size());
        arguments.insert(QStringLiteral("jvmArgumentsForTarget"), 0);
        arguments.insert(QStringLiteral("excludedGameEntries"), 0);
        arguments.insert(QStringLiteral("excludedJvmEntries"), 0);
        arguments.insert(QStringLiteral("featureRules"), 0);
        placeholders = placeholdersIn(facts.legacyArgumentsString);
        arguments.insert(QStringLiteral("placeholders"), stringsToJson(placeholders));
        QStringList unknown;
        for (const auto &name : placeholders) {
            if (!knownLaunchPlaceholders().contains(name)) unknown << name;
        }
        unknown.sort();
        arguments.insert(QStringLiteral("unknownPlaceholders"), stringsToJson(unknown));
        if (parts.isEmpty()) {
            evaluation.targetGaps = appendReason(
                evaluation.targetGaps, QStringLiteral("launch-arguments-invalid"),
                i18n::text("compat.check.arguments.no_legacy_values")
                    .arg(target.id));
        }
    } else {
        arguments.insert(QStringLiteral("gameArgumentsForTarget"), 0);
        arguments.insert(QStringLiteral("jvmArgumentsForTarget"), 0);
        arguments.insert(QStringLiteral("featureRules"), 0);
        arguments.insert(QStringLiteral("placeholders"), QJsonArray{});
        arguments.insert(QStringLiteral("unknownPlaceholders"), QJsonArray{});
    }
    evaluation.arguments = arguments;
    return evaluation;
}

QStringList jsonStringList(const QJsonValue &value)
{
    QStringList result;
    if (value.isArray()) {
        for (const auto &item : value.toArray()) {
            if (item.isString()) result << item.toString();
        }
    }
    return result;
}

QJsonObject buildJavaFacet(int major, const QString &component, bool declared, const QString &basis,
                           const QString &fallbackBasis, const QString &platformKey,
                           const QString &platformError, const QString &javaArchitecture,
                           bool catalogChecked, bool catalogOk, const QString &catalogError,
                           bool officialAvailable, const QString &officialComponent,
                           const QString &officialVersion, bool fallbackFromComponent,
                           const QString &officialDetail, bool requirementUnknown)
{
    QJsonObject requirement;
    requirement.insert(QStringLiteral("major"), major);
    requirement.insert(QStringLiteral("component"), component);
    requirement.insert(QStringLiteral("declared"), declared);
    requirement.insert(QStringLiteral("basis"), basis);
    requirement.insert(QStringLiteral("architecture"), javaArchitecture);
    if (!fallbackBasis.isEmpty()) requirement.insert(QStringLiteral("fallbackBasis"), fallbackBasis);

    QJsonObject java;
    java.insert(QStringLiteral("checked"), catalogChecked || !requirementUnknown);
    java.insert(QStringLiteral("requirement"), requirement);
    java.insert(QStringLiteral("platformKey"), platformKey);
    if (!platformError.isEmpty()) java.insert(QStringLiteral("platformError"), platformError);
    QJsonObject official;
    official.insert(QStringLiteral("checked"), catalogOk);
    official.insert(QStringLiteral("catalogOk"), catalogOk);
    if (!catalogError.isEmpty()) official.insert(QStringLiteral("catalogError"), catalogError);
    official.insert(QStringLiteral("available"), officialAvailable);
    if (!officialComponent.isEmpty()) official.insert(QStringLiteral("component"), officialComponent);
    if (!officialVersion.isEmpty()) official.insert(QStringLiteral("version"), officialVersion);
    official.insert(QStringLiteral("fallbackFromComponent"), fallbackFromComponent);
    if (!officialDetail.isEmpty()) official.insert(QStringLiteral("detail"), officialDetail);
    java.insert(QStringLiteral("officialRuntime"), official);
    java.insert(QStringLiteral("userProvidedAllowed"), major > 0);
    java.insert(QStringLiteral("source"),
                requirementUnknown ? QStringLiteral("unknown")
                                   : officialAvailable ? QStringLiteral("official")
                                                       : QStringLiteral("user-provided"));
    return java;
}

QString alternativeForMissingRuntime(const CompatTarget &target, const QString &javaArchitecture,
                                     int major, const QString &component)
{
    const auto runtime = component.isEmpty()
        ? QStringLiteral("Java %1").arg(major)
        : i18n::text("compat.check.java.runtime_with_component").arg(QString::number(major), component);
    if (target.architecture == QStringLiteral("arm64")) {
        return i18n::text("compat.check.java.official_missing_translation_hint")
            .arg(javaArchitecture, runtime);
    }
    return i18n::text("compat.check.java.official_missing_user_runtime").arg(javaArchitecture,
                                                                            runtime);
}

} // namespace

CompatCheckResult runCompatCheck(const CompatCheckOptions &options)
{
    CompatCheckResult result;
    auto fatal = [&result](const QString &message) {
        result.ok = false;
        result.error = message;
        result.report = QJsonObject{};
        result.summary = i18n::text("compat.check.failed").arg(message);
        return result;
    };

    const auto generatedAt = options.now.isEmpty() ? isoNow() : options.now;
    const QString cacheDirectory = QDir(options.catalogCacheDirectory).absolutePath();
    const QString manifestPath = QDir(cacheDirectory).filePath(
        QStringLiteral("version_manifest_v2.json"));
    const auto manifest = loadManifest(manifestPath, options.maxManifestBytes, options.maxVersions);
    if (!manifest.ok) return fatal(manifest.error);

    // 冻结清单与 catalog-index.json / catalog-snapshot.json 的校验值必须一致。
    auto indexPath = options.catalogIndexPath;
    auto indexPathExplicit = !indexPath.isEmpty();
    if (indexPath.isEmpty()) {
        const auto candidate = QDir(cacheDirectory).filePath(QStringLiteral("../catalog-index.json"));
        if (QFileInfo(candidate).isFile()) indexPath = candidate;
    }
    SideInput catalogIndex = loadSideInput(indexPath, options.maxManifestBytes);
    if (indexPathExplicit && !catalogIndex.present)
        return fatal(i18n::text("compat.check.catalog_index.read_failed").arg(catalogIndex.error));
    if (catalogIndex.present && !catalogIndex.ok && indexPathExplicit)
        return fatal(i18n::text("compat.check.catalog_index.invalid").arg(catalogIndex.error));

    auto snapshotPath = options.catalogSnapshotPath;
    auto snapshotPathExplicit = !snapshotPath.isEmpty();
    if (snapshotPath.isEmpty()) {
        const auto candidate =
            QDir(cacheDirectory).filePath(QStringLiteral("../catalog-snapshot.json"));
        if (QFileInfo(candidate).isFile()) snapshotPath = candidate;
    }
    SideInput catalogSnapshot = loadSideInput(snapshotPath, options.maxManifestBytes);
    if (snapshotPathExplicit && !catalogSnapshot.present)
        return fatal(i18n::text("compat.check.catalog_snapshot.read_failed")
                         .arg(catalogSnapshot.error));
    if (catalogSnapshot.present && !catalogSnapshot.ok && snapshotPathExplicit)
        return fatal(i18n::text("compat.check.catalog_snapshot.invalid").arg(catalogSnapshot.error));

    const bool indexUsable = catalogIndex.present && catalogIndex.ok;
    const bool snapshotUsable = catalogSnapshot.present && catalogSnapshot.ok;
    auto frozenMatches = [&manifest, &catalogIndex, &catalogSnapshot, &fatal, &result](
                             const QJsonObject &side, const QString &label) -> bool {
        const auto frozen = side.value(QStringLiteral("frozen_manifest")).toObject();
        const auto expectedSha1 = frozen.value(QStringLiteral("sha1")).toString();
        const auto expectedSha256 = frozen.value(QStringLiteral("sha256")).toString();
        if (!expectedSha1.isEmpty()
            && expectedSha1.compare(manifest.sha1, Qt::CaseInsensitive) != 0) {
            result.ok = false;
            result.error = i18n::text("compat.check.catalog.manifest_sha1_mismatch")
                               .arg(label, expectedSha1, manifest.sha1);
            return false;
        }
        if (!expectedSha256.isEmpty()
            && expectedSha256.compare(manifest.sha256, Qt::CaseInsensitive) != 0) {
            result.ok = false;
            result.error = i18n::text("compat.check.catalog.manifest_sha256_mismatch")
                               .arg(label, expectedSha256, manifest.sha256);
            return false;
        }
        const auto count = frozen.value(QStringLiteral("version_count")).toInt(-1);
        if (count >= 0 && count != manifest.versions.size()) {
            result.ok = false;
            result.error = i18n::text("compat.check.catalog.manifest_version_count_mismatch")
                               .arg(label)
                               .arg(count)
                               .arg(manifest.versions.size());
            return false;
        }
        return true;
    };
    bool indexMatches = false;
    bool snapshotMatches = false;
    if (indexUsable) {
        if (!frozenMatches(catalogIndex.root, QStringLiteral("catalog-index.json")))
            return fatal(result.error);
        indexMatches = true;
    }
    if (snapshotUsable) {
        if (!frozenMatches(catalogSnapshot.root, QStringLiteral("catalog-snapshot.json")))
            return fatal(result.error);
        snapshotMatches = true;
    }

    QString fetchedAt;
    QString fetchedAtSource;
    QString snapshotCompletedAt;
    QString liveManifestCheckedAt;
    if (snapshotUsable) {
        fetchedAt = catalogSnapshot.root.value(QStringLiteral("generated_at")).toString();
        if (!fetchedAt.isEmpty()) fetchedAtSource = QStringLiteral("catalog-snapshot.generated_at");
        snapshotCompletedAt = catalogSnapshot.root.value(QStringLiteral("completed_at")).toString();
        liveManifestCheckedAt = catalogSnapshot.root.value(QStringLiteral("live_manifest_check"))
                                    .toObject()
                                    .value(QStringLiteral("checked_at"))
                                    .toString();
    }
    if (fetchedAt.isEmpty() && indexUsable) {
        fetchedAt = catalogIndex.root.value(QStringLiteral("generated_at")).toString();
        if (!fetchedAt.isEmpty()) fetchedAtSource = QStringLiteral("catalog-index.generated_at");
    }

    // 附加缓存目录：未指定时自动识别缓存父目录下的 aux-assets-java。
    QString auxDirectory = options.auxDirectory;
    if (auxDirectory.isEmpty()) {
        const auto candidate =
            QDir(cacheDirectory).filePath(QStringLiteral("../aux-assets-java"));
        if (QFileInfo(candidate).isDir()) auxDirectory = QDir(candidate).absolutePath();
    } else {
        auxDirectory = QDir(auxDirectory).absolutePath();
    }
    auto aux = loadAuxMappings(auxDirectory, options);

    // 证据台账：指定路径但不存在/损坏时整体失败，避免静默丢失已有证据。
    if (!options.evidencePath.isEmpty() && !QFileInfo::exists(options.evidencePath))
        return fatal(i18n::text("compat.check.evidence.missing").arg(options.evidencePath));
    Ledger ledger = loadLedger(options.evidencePath, options.maxEvidenceBytes);
    if (!ledger.ok) return fatal(ledger.error);

    // 逐版本读取与核对。
    QVector<VersionFacts> factsList;
    factsList.reserve(manifest.versions.size());
    QHash<QString, IndexResult> indexCache;
    QSet<QString> consumedEvidence;
    QSet<QString> evidenceKeysSeen;
    QVector<QJsonObject> matrix;
    matrix.reserve(manifest.versions.size() * 6);
    QHash<QString, int> matrixPairIndex;

    QMap<QString, int> metadataStats;
    metadataStats.insert(QStringLiteral("total"), 0);
    metadataStats.insert(QStringLiteral("verified"), 0);
    metadataStats.insert(QStringLiteral("sha1Mismatch"), 0);
    metadataStats.insert(QStringLiteral("missing"), 0);
    metadataStats.insert(QStringLiteral("jsonInvalid"), 0);
    metadataStats.insert(QStringLiteral("idMismatch"), 0);
    metadataStats.insert(QStringLiteral("bytes"), 0);
    QMap<QString, int> downloadStats;
    downloadStats.insert(QStringLiteral("libraryFiles"), 0);
    downloadStats.insert(QStringLiteral("classifierFiles"), 0);
    downloadStats.insert(QStringLiteral("loggingConfigs"), 0);
    downloadStats.insert(QStringLiteral("invalidFiles"), 0);
    QMap<QString, int> assetStats;
    assetStats.insert(QStringLiteral("declaredReferences"), 0);
    assetStats.insert(QStringLiteral("uniqueDeclared"), 0);
    assetStats.insert(QStringLiteral("present"), 0);
    assetStats.insert(QStringLiteral("verified"), 0);
    assetStats.insert(QStringLiteral("failed"), 0);
    assetStats.insert(QStringLiteral("bytes"), 0);

    const auto targets = compatTargets();

    for (const auto &entry : manifest.versions) {
        VersionFacts facts;
        facts.entry = entry;
        metadataStats[QStringLiteral("total")] += 1;
        if (entry.sha1.isEmpty()) {
            facts.metadataGaps = appendReason(
                facts.metadataGaps, QStringLiteral("metadata-sha1-missing"),
                i18n::text("compat.check.version.no_sha1")
                    .arg(entry.id));
            facts.metadataPath = QDir(cacheDirectory).filePath(QStringLiteral("versions/"));
        } else {
            facts.metadataPath = QDir(cacheDirectory).filePath(QStringLiteral("versions/")
                                                               + entry.sha1
                                                               + QStringLiteral(".json"));
            auto read = readBounded(facts.metadataPath, options.maxMetadataBytes);
            if (!read.exists) {
                metadataStats[QStringLiteral("missing")] += 1;
                facts.metadataGaps = appendReason(
                    facts.metadataGaps, QStringLiteral("metadata-missing"),
                    i18n::text("compat.check.version.description_missing")
                        .arg(entry.id, facts.metadataPath, entry.sha1));
            } else if (!read.ok) {
                metadataStats[QStringLiteral("missing")] += 1;
                facts.metadataGaps = appendReason(
                    facts.metadataGaps, QStringLiteral("metadata-unreadable"),
                    i18n::text("compat.check.version.description_unreadable").arg(entry.id, read.error));
            } else {
                facts.metadataBytes = read.bytes.size();
                metadataStats[QStringLiteral("bytes")] += read.bytes.size();
                facts.metadataSha1Actual = sha1Hex(read.bytes);
                if (facts.metadataSha1Actual.compare(entry.sha1, Qt::CaseInsensitive) != 0) {
                    metadataStats[QStringLiteral("sha1Mismatch")] += 1;
                    facts.metadataGaps = appendReason(
                        facts.metadataGaps, QStringLiteral("metadata-sha1-mismatch"),
                        i18n::text("compat.check.version.description_sha1_mismatch")
                            .arg(entry.id, facts.metadataSha1Actual, entry.sha1,
                                 facts.metadataPath));
                } else {
                    const auto document = QJsonDocument::fromJson(read.bytes);
                    if (!document.isObject()) {
                        metadataStats[QStringLiteral("jsonInvalid")] += 1;
                        facts.metadataGaps = appendReason(
                            facts.metadataGaps, QStringLiteral("metadata-invalid-json"),
                            i18n::text("compat.check.version.description_not_object")
                                .arg(entry.id, facts.metadataPath));
                    } else {
                        facts.metadata = document.object();
                        facts.metadataTrusted = true;
                        metadataStats[QStringLiteral("verified")] += 1;
                        const auto idInFile =
                            facts.metadata.value(QStringLiteral("id")).toString();
                        if (idInFile != entry.id) {
                            metadataStats[QStringLiteral("idMismatch")] += 1;
                            facts.metadataIdMatch = false;
                            facts.metadataGaps = appendReason(
                                facts.metadataGaps, QStringLiteral("metadata-id-mismatch"),
                                i18n::text("compat.check.version.id_mismatch")
                                    .arg(entry.id, idInFile));
                        }
                    }
                }
            }
        }
        facts.versionGaps = facts.metadataGaps;

        if (facts.metadataTrusted) {
            const auto &data = facts.metadata;
            facts.mainClass = data.value(QStringLiteral("mainClass")).toString();
            if (facts.mainClass.trimmed().isEmpty()) {
                facts.versionGaps = appendReason(
                    facts.versionGaps, QStringLiteral("main-class-missing"),
                    i18n::text("compat.check.version.missing_main_class").arg(entry.id));
            }

            const auto client = data.value(QStringLiteral("downloads")).toObject()
                                    .value(QStringLiteral("client")).toObject();
            if (client.isEmpty()) {
                facts.versionGaps = appendReason(
                    facts.versionGaps, QStringLiteral("client-download-missing"),
                    i18n::text("compat.check.version.missing_client_download").arg(entry.id));
            } else {
                const auto clientSha1 = client.value(QStringLiteral("sha1")).toString();
                const auto clientSize = client.value(QStringLiteral("size")).toInteger(-1);
                const auto clientUrl = client.value(QStringLiteral("url")).toString();
                if (!validSha1(clientSha1) || clientSize < 0 || clientUrl.isEmpty()) {
                    facts.versionGaps = appendReason(
                        facts.versionGaps, QStringLiteral("client-download-invalid"),
                        i18n::text("compat.check.version.invalid_client_download")
                            .arg(entry.id, clientSha1)
                            .arg(clientSize)
                            .arg(clientUrl.isEmpty() ? i18n::text("compat.check.empty_value") : clientUrl));
                }
            }

            // 下载项声明：客户端已单独核对；这里核对每个依赖库 artifact、旧式
            // classifiers 与日志配置的 sha1/size/path/url 是否有效（只读声明，不下载）。
            int libraryFiles = 0;
            int classifierFiles = 0;
            bool loggingConfig = false;
            QStringList downloadProblems;
            auto checkDownloadEntry = [&downloadProblems](const QJsonObject &file,
                                                          const QString &label) {
                const auto sha1 = file.value(QStringLiteral("sha1")).toString();
                const auto size = file.value(QStringLiteral("size")).toInteger(-1);
                const auto path = file.value(QStringLiteral("path")).toString();
                const auto url = file.value(QStringLiteral("url")).toString();
                if (!validSha1(sha1) || size < 0 || !mcmeta::safeRelative(path)
                    || url.isEmpty()) {
                    downloadProblems
                        << i18n::text("compat.check.version.invalid_download_item")
                               .arg(label,
                                    sha1.isEmpty() ? i18n::text("compat.check.empty_value") : sha1)
                               .arg(size)
                               .arg(path.isEmpty() ? i18n::text("compat.check.empty_value") : path,
                                    url.isEmpty() ? i18n::text("compat.check.empty_value") : url);
                }
            };
            for (const auto &libraryValue : data.value(QStringLiteral("libraries")).toArray()) {
                const auto library = libraryValue.toObject();
                const auto name = library.value(QStringLiteral("name")).toString();
                const auto downloads = library.value(QStringLiteral("downloads")).toObject();
                const auto artifact = downloads.value(QStringLiteral("artifact")).toObject();
                if (!artifact.isEmpty()) {
                    ++libraryFiles;
                    checkDownloadEntry(artifact,
                                       name.isEmpty() ? i18n::text("compat.check.unnamed_library") : name);
                }
                const auto classifiers = downloads.value(QStringLiteral("classifiers")).toObject();
                for (auto it = classifiers.constBegin(); it != classifiers.constEnd(); ++it) {
                    ++classifierFiles;
                    checkDownloadEntry(it.value().toObject(),
                                       QStringLiteral("%1:%2")
                                           .arg(name.isEmpty() ? i18n::text("compat.check.unnamed_library")
                                                               : name,
                                                it.key()));
                }
            }
            const auto loggingFile = data.value(QStringLiteral("logging")).toObject()
                                         .value(QStringLiteral("client")).toObject()
                                         .value(QStringLiteral("file")).toObject();
            if (!loggingFile.isEmpty()) {
                loggingConfig = true;
                const auto id = loggingFile.value(QStringLiteral("id")).toString();
                const auto logSha1 = loggingFile.value(QStringLiteral("sha1")).toString();
                const auto logSize = loggingFile.value(QStringLiteral("size")).toInteger(-1);
                const auto logUrl = loggingFile.value(QStringLiteral("url")).toString();
                if (id.isEmpty() || !mcmeta::safeRelative(id) || id.contains(QLatin1Char('/'))
                    || !validSha1(logSha1) || logSize < 0 || logUrl.isEmpty()) {
                    downloadProblems
                        << i18n::text("compat.check.version.invalid_logging_download")
                               .arg(id.isEmpty() ? i18n::text("compat.check.empty_value") : id,
                                    logSha1.isEmpty() ? i18n::text("compat.check.empty_value") : logSha1)
                               .arg(logSize)
                               .arg(logUrl.isEmpty() ? i18n::text("compat.check.empty_value") : logUrl);
                }
            }
            downloadStats[QStringLiteral("libraryFiles")] += libraryFiles;
            downloadStats[QStringLiteral("classifierFiles")] += classifierFiles;
            downloadStats[QStringLiteral("loggingConfigs")] += loggingConfig ? 1 : 0;
            downloadStats[QStringLiteral("invalidFiles")] += downloadProblems.size();
            for (const auto &problem : downloadProblems) {
                facts.versionGaps = appendReason(
                    facts.versionGaps, QStringLiteral("download-item-invalid"),
                    i18n::text("compat.check.version.download_declaration_invalid").arg(entry.id, problem));
            }
            facts.downloadItemsFacet.insert(QStringLiteral("checked"), true);
            facts.downloadItemsFacet.insert(QStringLiteral("libraryFiles"), libraryFiles);
            facts.downloadItemsFacet.insert(QStringLiteral("classifierFiles"), classifierFiles);
            facts.downloadItemsFacet.insert(QStringLiteral("loggingConfig"), loggingConfig);
            facts.downloadItemsFacet.insert(QStringLiteral("problems"),
                                            stringsToJson(downloadProblems));

            const bool legacy = legacy::usesLegacyArguments(data);
            const auto argumentsValue = data.value(QStringLiteral("arguments"));
            const bool modern =
                argumentsValue.isObject()
                && argumentsValue.toObject().value(QStringLiteral("game")).isArray();
            if (legacy) {
                facts.argumentStyle = QStringLiteral("minecraftArguments");
                facts.legacyArgumentsString =
                    data.value(QStringLiteral("minecraftArguments")).toString();
                facts.legacyPre16 = legacy::usesPre16Assets(data);
                if (legacy::splitArguments(facts.legacyArgumentsString).isEmpty()) {
                    facts.versionGaps = appendReason(
                        facts.versionGaps, QStringLiteral("launch-arguments-invalid"),
                        i18n::text("compat.check.version.legacy_arguments_empty")
                            .arg(entry.id));
                }
            } else if (modern) {
                facts.argumentStyle = QStringLiteral("arguments");
                facts.modernGameArguments = argumentsValue.toObject()
                                                .value(QStringLiteral("game"))
                                                .toArray();
                const auto jvm = argumentsValue.toObject().value(QStringLiteral("jvm"));
                if (jvm.isArray()) facts.modernJvmArguments = jvm.toArray();
                if (facts.modernGameArguments.isEmpty()) {
                    facts.versionGaps = appendReason(
                        facts.versionGaps, QStringLiteral("launch-arguments-missing"),
                        i18n::text("compat.check.version.game_arguments_empty").arg(entry.id));
                }
            } else {
                facts.argumentStyle = QStringLiteral("missing");
                const bool hasLegacyField =
                    data.contains(QStringLiteral("minecraftArguments"));
                const bool hasArgumentsField = data.contains(QStringLiteral("arguments"));
                facts.versionGaps = appendReason(
                    facts.versionGaps, QStringLiteral("launch-arguments-missing"),
                    i18n::text("compat.check.version.missing_launch_arguments")
                        .arg(entry.id,
                             hasLegacyField ? QStringLiteral("minecraftArguments ") : QString(),
                             hasArgumentsField ? QStringLiteral("arguments") : QString()));
            }

            const auto java = data.value(QStringLiteral("javaVersion")).toObject();
            facts.javaMajor = java.value(QStringLiteral("majorVersion")).toInt();
            facts.javaComponent = java.value(QStringLiteral("component")).toString();
            if (facts.javaMajor > 0) {
                facts.javaDeclared = true;
                facts.javaBasis = QStringLiteral("version-declaration");
                if (facts.javaComponent.isEmpty()) facts.javaComponent = QString();
            } else {
                facts.javaMajor = 0;
                facts.javaComponent.clear();
                const auto fallback = legacy::javaFallback(data);
                if (fallback.applicable) {
                    facts.javaMajor = fallback.major;
                    facts.javaComponent = fallback.component;
                    facts.javaFallback = true;
                    facts.javaBasis = QStringLiteral("legacy-java-fallback");
                    facts.javaFallbackBasis = fallback.basis;
                } else {
                    facts.javaBasis = QStringLiteral("missing");
                }
            }

            const auto assetIndexValue = data.value(QStringLiteral("assetIndex"));
            if (!assetIndexValue.isObject() || assetIndexValue.toObject().isEmpty()) {
                facts.indexDeclared = false;
                facts.versionGaps = appendReason(
                    facts.versionGaps, QStringLiteral("asset-index-missing"),
                    i18n::text("compat.check.version.missing_asset_index").arg(entry.id));
            } else {
                facts.indexDeclared = true;
                facts.indexChecked = true;
                const auto declaration = assetIndexValue.toObject();
                const auto cacheKey = declaration.value(QStringLiteral("sha1")).toString();
                (void)cacheKey;
                facts.index = loadAssetIndex(declaration, entry.id, aux, options, &indexCache);
                assetStats[QStringLiteral("declaredReferences")] += 1;
                appendJsonArray(&facts.versionGaps, facts.index.gaps);
            }
        }
        factsList.append(facts);
    }

    // 统计唯一资源索引。
    {
        QSet<QString> seenIndexes;
        for (const auto &facts : factsList) {
            if (!facts.indexChecked) continue;
            const auto key = facts.index.sha1.isEmpty() ? facts.index.url : facts.index.sha1;
            if (seenIndexes.contains(key)) continue;
            seenIndexes.insert(key);
            assetStats[QStringLiteral("uniqueDeclared")] += 1;
            if (facts.index.present) assetStats[QStringLiteral("present")] += 1;
            if (facts.index.ok) assetStats[QStringLiteral("verified")] += 1;
            else assetStats[QStringLiteral("failed")] += 1;
            assetStats[QStringLiteral("bytes")] += qMax<qint64>(0, facts.index.actualBytes);
        }
    }

    // 逐版本 × 六目标生成 5616 条组合记录。
    for (const auto &facts : factsList) {
        for (const auto &target : targets) {
            QJsonObject record;
            const auto fallbackPairKey = pairKey(facts.entry.id, target.id);
            if (!facts.metadataTrusted) {
                QJsonObject libraries{{QStringLiteral("checked"), false}};
                QJsonObject arguments{{QStringLiteral("checked"), false}};
                QJsonObject assetIndex{{QStringLiteral("checked"), false}};
                QJsonObject java{{QStringLiteral("checked"), false}};
                record.insert(QStringLiteral("key"),
                              QStringLiteral("vanilla:%1|%2|unchecked").arg(facts.entry.id,
                                                                            target.id));
                record.insert(QStringLiteral("kind"), kKindVanilla);
                record.insert(QStringLiteral("version"), facts.entry.id);
                record.insert(QStringLiteral("versionType"), facts.entry.type);
                record.insert(QStringLiteral("metadataSha1"), facts.entry.sha1);
                record.insert(QStringLiteral("target"), target.id);
                record.insert(QStringLiteral("platform"), target.platform);
                record.insert(QStringLiteral("architecture"), target.architecture);
                record.insert(QStringLiteral("hostArchitecture"), target.hostArchitecture);
                record.insert(QStringLiteral("gameArchitecture"), target.hostArchitecture);
                record.insert(QStringLiteral("runtimeMode"), kRuntimeUnavailable);
                record.insert(QStringLiteral("status"), kStatusInputMissing);
                record.insert(QStringLiteral("planAvailable"), false);
                record.insert(QStringLiteral("requiresUserJava"), false);
                record.insert(QStringLiteral("officialRuntimeAvailable"), false);
                record.insert(QStringLiteral("java"), java);
                record.insert(QStringLiteral("arguments"), arguments);
                record.insert(QStringLiteral("downloadItems"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("libraries"), libraries);
                record.insert(QStringLiteral("assetIndex"), assetIndex);
                record.insert(QStringLiteral("inputGaps"), facts.versionGaps);
                record.insert(QStringLiteral("limitations"), QJsonArray{});
                record.insert(QStringLiteral("pendingReasons"), QJsonArray{});
                record.insert(QStringLiteral("notes"), QJsonArray{});
                record.insert(QStringLiteral("evidence"), QJsonValue::Null);
                matrixPairIndex.insert(fallbackPairKey, matrix.size());
                matrix.append(record);
                continue;
            }

            auto evaluation = evaluateTarget(facts, target);
            QJsonArray inputGaps = facts.versionGaps;
            appendJsonArray(&inputGaps, evaluation.targetGaps);
            QJsonArray limitations = evaluation.limitations;
            QJsonArray pendingReasons = evaluation.pendingReasons;
            QStringList notes = evaluation.notes;

            if (facts.javaFallback && !facts.javaFallbackBasis.isEmpty()
                && !notes.contains(facts.javaFallbackBasis))
                notes << facts.javaFallbackBasis;

            // Java 选择与官方运行时覆盖。
            bool requirementUnknown = !(facts.javaMajor > 0);
            const QString javaArchitecture = evaluation.gameArchitecture;
            QString platformKey;
            QString platformError;
            bool officialAvailable = false;
            QString officialComponent;
            QString officialVersion;
            bool fallbackFromComponent = false;
            QString officialDetail;
            bool catalogChecked = false;
            bool catalogOk = false;
            QString catalogError;
            bool keyPresent = false;
            if (requirementUnknown) {
                pendingReasons = appendReason(
                    pendingReasons, QStringLiteral("java-requirement-unknown"),
                    i18n::text("compat.check.java.legacy_fallback_unavailable")
                        .arg(facts.entry.id));
            } else {
                platformKey = javaPlatformKey(target.metadataPlatform, javaArchitecture,
                                              &platformError);
                if (platformKey.isEmpty()) {
                    officialDetail = platformError.isEmpty()
                        ? javaPlatformErrorText(target.metadataPlatform, javaArchitecture)
                        : platformError;
                } else {
                    ensureJavaCatalog(&aux, options);
                    catalogChecked = aux.javaLoaded;
                    catalogOk = aux.javaOk;
                    catalogError = aux.javaError;
                    if (!aux.javaOk) {
                        if (!aux.javaError.isEmpty())
                            catalogError = aux.javaError;
                        else
                            catalogError = i18n::text("compat.check.java.catalog_unavailable");
                        inputGaps = appendReason(
                            inputGaps,
                            aux.javaPresent ? QStringLiteral("java-catalog-invalid")
                                            : QStringLiteral("java-catalog-missing"),
                            i18n::text("compat.check.java.official_coverage_check_failed")
                                .arg(QString::number(facts.javaMajor), facts.javaComponent,
                                     catalogError));
                    } else {
                        keyPresent = aux.javaRoot.contains(platformKey)
                            && aux.javaRoot.value(platformKey).isObject();
                        if (!keyPresent) {
                            officialDetail = i18n::text("compat.check.java.platform_missing_in_catalog")
                                                 .arg(platformKey);
                        } else {
                            if (!aux.javaEntries.contains(platformKey)) {
                                QString parseError;
                                aux.javaEntries.insert(
                                    platformKey,
                                    parseJavaRuntimes(aux.javaBody, platformKey, &parseError));
                                aux.javaPlatformErrors.insert(platformKey, parseError);
                            }
                            const auto entries = aux.javaEntries.value(platformKey);
                            JavaRuntimeEntry chosen;
                            QString chooseError;
                            if (!entries.isEmpty()
                                && chooseJavaRuntime(entries, facts.javaComponent,
                                                     facts.javaMajor, &chosen, &chooseError)) {
                                officialAvailable = true;
                                officialComponent = chosen.component;
                                officialVersion = chosen.version;
                                fallbackFromComponent = facts.javaDeclared
                                    && !facts.javaComponent.isEmpty()
                                    && chosen.component != facts.javaComponent;
                                if (fallbackFromComponent) {
                                    notes << i18n::text("compat.check.java.arm64_component_fallback")
                                                 .arg(facts.javaComponent)
                                                 .arg(facts.javaMajor)
                                                 .arg(chosen.component, chosen.version);
                                }
                            } else {
                                officialDetail = chooseError.isEmpty()
                                    ? aux.javaPlatformErrors.value(platformKey)
                                    : chooseError;
                                if (officialDetail.isEmpty())
                                    officialDetail =
                                        i18n::text("compat.check.java.no_entry_for_major")
                                            .arg(platformKey)
                                            .arg(facts.javaMajor);
                            }
                        }
                    }
                }
                if (!officialAvailable) {
                    const auto targetContext = i18n::text("compat.check.java.requirement")
                                                   .arg(facts.entry.id, target.metadataPlatform,
                                                        javaArchitecture)
                                                   .arg(facts.javaMajor)
                                                   .arg(facts.javaComponent.isEmpty()
                                                            ? QString()
                                                            : i18n::text("compat.check.java.component_suffix")
                                                                  .arg(facts.javaComponent));
                    const auto alternative = alternativeForMissingRuntime(
                        target, javaArchitecture, facts.javaMajor, facts.javaComponent);
                    limitations = appendReason(
                        limitations, QStringLiteral("official-runtime-missing"),
                        i18n::text("compat.check.java.requirement_official_unavailable")
                            .arg(targetContext,
                                 officialDetail.isEmpty()
                                     ? i18n::text("compat.check.java.platform_not_provided")
                                     : officialDetail),
                        alternative);
                }
            }
            const auto javaFacet = buildJavaFacet(
                facts.javaMajor, facts.javaComponent, facts.javaDeclared, facts.javaBasis,
                facts.javaFallbackBasis, platformKey, platformError, javaArchitecture,
                catalogChecked, catalogOk, catalogError, officialAvailable, officialComponent,
                officialVersion, fallbackFromComponent, officialDetail, requirementUnknown);

            // 评估方案是否可用，以及输出状态。
            const bool javaCatalogGap = !inputGaps.isEmpty()
                && [&inputGaps]() {
                       for (const auto &value : inputGaps) {
                           const auto code = value.toObject()
                                                 .value(QStringLiteral("code"))
                                                 .toString();
                           if (code == QStringLiteral("java-catalog-missing")
                               || code == QStringLiteral("java-catalog-invalid"))
                               return true;
                       }
                       return false;
                   }();
            const QJsonObject assetIndex = facts.indexChecked
                ? indexResultToJson(facts.index)
                : QJsonObject{{QStringLiteral("checked"), false}};
            if (facts.indexChecked && facts.index.ok) {
                if (facts.index.virtualLayout) {
                    const auto note = i18n::text("compat.check.asset_layout.virtual_note")
                                          .arg(facts.index.id);
                    if (!notes.contains(note)) notes << note;
                } else if (facts.index.mapToResources) {
                    const auto note = i18n::text("compat.check.asset_layout.map_to_resources_note");
                    if (!notes.contains(note)) notes << note;
                }
                if (facts.legacyPre16) {
                    const auto note = i18n::text("compat.check.asset_layout.legacy_home_note");
                    if (!notes.contains(note)) notes << note;
                }
            }

            // 证据只按精确组合匹配：游戏版本 + 目标平台/架构 + 游戏运行架构 + 运行方式 + Java。
            CompatEvidenceRecord planned;
            planned.kind = kKindVanilla;
            planned.version = facts.entry.id;
            planned.target = target.id;
            planned.platform = target.platform;
            planned.architecture = target.architecture;
            planned.gameArchitecture = evaluation.gameArchitecture;
            planned.runtimeMode = evaluation.runtimeMode;
            planned.javaMajor = facts.javaMajor;
            planned.javaComponent = facts.javaComponent;
            const auto plannedKey = (facts.javaMajor > 0
                                     && evaluation.runtimeMode != kRuntimeUnavailable)
                ? planned.key()
                : QString();
            const CompatEvidenceRecord *attached = nullptr;
            if (!plannedKey.isEmpty() && ledger.byKey.contains(plannedKey)) {
                attached = &ledger.records.at(ledger.byKey.value(plannedKey));
                consumedEvidence.insert(plannedKey);
            }
            const bool planAvailable = inputGaps.isEmpty() && evaluation.runtimeUsable
                && !requirementUnknown && !javaCatalogGap
                && (officialAvailable || facts.javaMajor > 0)
                && !(attached && attached->status == kStatusLimitation);
            const bool requiresUserJava = planAvailable && !officialAvailable;

            QString status;
            if (!inputGaps.isEmpty()) status = kStatusInputMissing;
            else if (attached) status = attached->status;
            else if (evaluation.runtimeUsable) status = kStatusPending;
            else if (evaluation.translationUnconfirmed) status = kStatusPending;
            else if (!evaluation.concreteMissing && evaluation.ambiguousMissing)
                status = kStatusPending;
            else status = kStatusLimitation;

            if (attached && attached->status == kStatusLimitation
                && !attached->evidence.limitation.isEmpty()) {
                addUniqueReason(&limitations, QStringLiteral("recorded-limitation"),
                                attached->evidence.limitation, attached->evidence.alternative);
            }
            if (attached && attached->status == kStatusPending) {
                addUniqueReason(&pendingReasons, QStringLiteral("recorded-pending"),
                                attached->evidence.observation.isEmpty()
                                    ? i18n::text("compat.check.pending_ledger_note")
                                    : attached->evidence.observation);
            }

            record.insert(QStringLiteral("key"),
                          plannedKey.isEmpty()
                              ? QStringLiteral("vanilla:%1|%2|unchecked").arg(facts.entry.id,
                                                                              target.id)
                              : plannedKey);
            record.insert(QStringLiteral("kind"), kKindVanilla);
            record.insert(QStringLiteral("version"), facts.entry.id);
            record.insert(QStringLiteral("versionType"), facts.entry.type);
            record.insert(QStringLiteral("metadataSha1"), facts.entry.sha1);
            record.insert(QStringLiteral("target"), target.id);
            record.insert(QStringLiteral("platform"), target.platform);
            record.insert(QStringLiteral("architecture"), target.architecture);
            record.insert(QStringLiteral("hostArchitecture"), target.hostArchitecture);
            record.insert(QStringLiteral("gameArchitecture"), evaluation.gameArchitecture);
            record.insert(QStringLiteral("runtimeMode"), evaluation.runtimeMode);
            record.insert(QStringLiteral("status"), status);
            record.insert(QStringLiteral("planAvailable"), planAvailable);
            record.insert(QStringLiteral("requiresUserJava"), requiresUserJava);
            record.insert(QStringLiteral("officialRuntimeAvailable"), officialAvailable);
            record.insert(QStringLiteral("java"), javaFacet);
            record.insert(QStringLiteral("arguments"), evaluation.arguments);
            record.insert(QStringLiteral("downloadItems"), facts.downloadItemsFacet);
            record.insert(QStringLiteral("libraries"), evaluation.libraries);
            record.insert(QStringLiteral("assetIndex"), assetIndex);
            record.insert(QStringLiteral("inputGaps"), inputGaps);
            record.insert(QStringLiteral("limitations"), limitations);
            record.insert(QStringLiteral("pendingReasons"), pendingReasons);
            record.insert(QStringLiteral("notes"), stringsToJson(notes));
            record.insert(QStringLiteral("evidence"),
                          attached ? QJsonValue(attachedEvidenceJson(*attached))
                                   : QJsonValue(QJsonValue::Null));
            matrixPairIndex.insert(fallbackPairKey, matrix.size());
            matrix.append(record);
        }
    }

    // 清单内全部组合的完整性核对。
    QHash<QString, int> pairCounts;
    QSet<QString> recordKeys;
    QJsonArray duplicateKeys;
    for (const auto &record : matrix) {
        const auto pair = pairKey(record.value(QStringLiteral("version")).toString(),
                                  record.value(QStringLiteral("target")).toString());
        pairCounts[pair] += 1;
        const auto key = record.value(QStringLiteral("key")).toString();
        if (recordKeys.contains(key)) duplicateKeys.append(key);
        recordKeys.insert(key);
    }
    QJsonArray duplicatePairs;
    QJsonArray missingPairs;
    QStringList duplicatePairList;
    for (auto it = pairCounts.constBegin(); it != pairCounts.constEnd(); ++it) {
        if (it.value() > 1) {
            QString pair = it.key();
            pair.replace(QChar(0x1f), QLatin1Char('/'));
            duplicatePairList << pair;
        }
    }
    duplicatePairList.sort();
    for (const auto &pair : duplicatePairList) duplicatePairs.append(pair);
    QJsonArray missingVersionIds;
    for (const auto &entry : manifest.versions) {
        for (const auto &target : targets) {
            const auto pair = pairKey(entry.id, target.id);
            if (pairCounts.value(pair) != 1) {
                missingPairs.append(entry.id + QLatin1Char('/') + target.id);
                if (!missingVersionIds.contains(entry.id)) missingVersionIds.append(entry.id);
            }
        }
    }
    const int expectedCombinations = manifest.versions.size() * targets.size();
    const bool completenessOk = matrix.size() == expectedCombinations
        && duplicateKeys.isEmpty() && duplicatePairs.isEmpty() && missingPairs.isEmpty()
        && recordKeys.size() == matrix.size();
    QJsonObject completeness;
    completeness.insert(QStringLiteral("expectedCombinations"), expectedCombinations);
    completeness.insert(QStringLiteral("records"), matrix.size());
    completeness.insert(QStringLiteral("uniqueKeys"), recordKeys.size());
    completeness.insert(QStringLiteral("duplicateKeys"), duplicateKeys);
    completeness.insert(QStringLiteral("duplicatePairs"), duplicatePairs);
    completeness.insert(QStringLiteral("missingPairs"), missingPairs);
    completeness.insert(QStringLiteral("missingVersionIds"), missingVersionIds);
    completeness.insert(QStringLiteral("complete"), completenessOk);

    // 组件（加载器与 OptiFine）按已核对兼容版本另列。
    QVector<QJsonObject> components;
    QMap<QString, int> componentStatusCounts;
    QJsonArray componentVerified;
    for (const auto &definition : componentDefs()) {
        for (const auto &target : targets) {
            QJsonObject record;
            const auto baseIndex =
                matrixPairIndex.value(pairKey(definition.gameVersion, target.id), -1);
            QJsonObject component;
            component.insert(QStringLiteral("family"), definition.family);
            component.insert(QStringLiteral("name"), definition.name);
            component.insert(QStringLiteral("version"), definition.version);
            component.insert(QStringLiteral("gameVersion"), definition.gameVersion);
            component.insert(QStringLiteral("category"), definition.category);
            component.insert(QStringLiteral("note"), definition.note);
            record.insert(QStringLiteral("kind"), kKindComponent);
            record.insert(QStringLiteral("version"), definition.gameVersion);
            record.insert(QStringLiteral("component"), component);
            record.insert(QStringLiteral("target"), target.id);
            record.insert(QStringLiteral("platform"), target.platform);
            record.insert(QStringLiteral("architecture"), target.architecture);
            record.insert(QStringLiteral("hostArchitecture"), target.hostArchitecture);

            QStringList notes;
            notes << definition.note;
            QJsonArray inputGaps;
            QJsonArray limitations;
            QJsonArray pendingReasons;
            QJsonObject javaFacet{{QStringLiteral("checked"), false}};
            QJsonObject librariesFacet{{QStringLiteral("checked"), false}};
            QJsonObject argumentsFacet{{QStringLiteral("checked"), false}};
            QJsonObject downloadItemsFacet{{QStringLiteral("checked"), false}};
            QJsonObject assetIndexFacet{{QStringLiteral("checked"), false}};
            QString runtimeMode = kRuntimeUnavailable;
            QString gameArchitecture = target.hostArchitecture;
            int javaMajor = 0;
            QString javaComponent;
            bool planAvailable = false;
            bool requiresUserJava = false;
            bool officialRuntimeAvailable = false;
            bool baseKnown = false;
            QString baseStatus;
            QString key;
            const CompatEvidenceRecord *attached = nullptr;

            if (baseIndex >= 0) {
                baseKnown = true;
                const auto &base = matrix.at(baseIndex);
                baseStatus = base.value(QStringLiteral("status")).toString();
                runtimeMode = base.value(QStringLiteral("runtimeMode")).toString();
                gameArchitecture = base.value(QStringLiteral("gameArchitecture")).toString();
                javaFacet = base.value(QStringLiteral("java")).toObject();
                librariesFacet = base.value(QStringLiteral("libraries")).toObject();
                argumentsFacet = base.value(QStringLiteral("arguments")).toObject();
                downloadItemsFacet = base.value(QStringLiteral("downloadItems")).toObject();
                assetIndexFacet = base.value(QStringLiteral("assetIndex")).toObject();
                inputGaps = base.value(QStringLiteral("inputGaps")).toArray();
                limitations = base.value(QStringLiteral("limitations")).toArray();
                pendingReasons = base.value(QStringLiteral("pendingReasons")).toArray();
                requiresUserJava = base.value(QStringLiteral("requiresUserJava")).toBool(false);
                officialRuntimeAvailable =
                    base.value(QStringLiteral("officialRuntimeAvailable")).toBool(false);
                for (const auto &note : jsonStringList(base.value(QStringLiteral("notes")))) {
                    if (!notes.contains(note)) notes << note;
                }
                const auto requirement = javaFacet.value(QStringLiteral("requirement")).toObject();
                javaMajor = requirement.value(QStringLiteral("major")).toInt();
                javaComponent = requirement.value(QStringLiteral("component")).toString();

                CompatEvidenceRecord planned;
                planned.kind = kKindComponent;
                planned.componentFamily = definition.family;
                planned.componentName = definition.name;
                planned.componentVersion = definition.version;
                planned.version = definition.gameVersion;
                planned.target = target.id;
                planned.platform = target.platform;
                planned.architecture = target.architecture;
                planned.gameArchitecture = gameArchitecture;
                planned.runtimeMode = runtimeMode;
                planned.javaMajor = javaMajor;
                planned.javaComponent = javaComponent;
                key = (javaMajor > 0 && runtimeMode != kRuntimeUnavailable) ? planned.key()
                                                                             : QString();
                if (!key.isEmpty() && ledger.byKey.contains(key)) {
                    attached = &ledger.records.at(ledger.byKey.value(key));
                    consumedEvidence.insert(key);
                }

                if (!inputGaps.isEmpty()) {
                    // 基础版本当前批次输入缺失：组件组合同样无法检查。
                } else if (attached) {
                    planAvailable = attached->status == kStatusVerified
                        ? base.value(QStringLiteral("planAvailable")).toBool(false)
                        : false;
                } else if (baseStatus == kStatusLimitation) {
                    planAvailable = false;
                    addUniqueReason(&pendingReasons, QStringLiteral("component-base-limitation"),
                                    i18n::text("compat.check.component.base_incompatible")
                                        .arg(definition.gameVersion, target.id));
                } else {
                    planAvailable = false;
                    addUniqueReason(&pendingReasons,
                                    QStringLiteral("component-evidence-missing"),
                                    i18n::text("compat.check.component.no_evidence_pending")
                                        .arg(target.id));
                }
            } else {
                inputGaps = appendReason(
                    inputGaps, QStringLiteral("base-version-not-in-catalog"),
                    i18n::text("compat.check.component.base_version_not_in_batch")
                        .arg(definition.gameVersion));
                addUniqueReason(&pendingReasons, QStringLiteral("component-evidence-missing"),
                                i18n::text("compat.check.component.no_evidence_base_not_in_batch")
                                    .arg(target.id));
            }

            QString status;
            if (!inputGaps.isEmpty()) status = kStatusInputMissing;
            else if (attached) status = attached->status;
            else if (baseKnown && baseStatus == kStatusLimitation) status = kStatusLimitation;
            else status = kStatusPending;

            if (attached && attached->status == kStatusLimitation
                && !attached->evidence.limitation.isEmpty()) {
                addUniqueReason(&limitations, QStringLiteral("recorded-limitation"),
                                attached->evidence.limitation, attached->evidence.alternative);
            }
            if (attached && attached->status == kStatusPending) {
                addUniqueReason(&pendingReasons, QStringLiteral("recorded-pending"),
                                attached->evidence.observation.isEmpty()
                                    ? i18n::text("compat.check.pending_ledger_note")
                                    : attached->evidence.observation);
            }

            record.insert(QStringLiteral("key"),
                          key.isEmpty()
                              ? QStringLiteral("component:%1:%2|%3|%4|unchecked")
                                    .arg(definition.family, definition.version,
                                         definition.gameVersion, target.id)
                              : key);
            record.insert(QStringLiteral("gameArchitecture"), gameArchitecture);
            record.insert(QStringLiteral("runtimeMode"), runtimeMode);
            record.insert(QStringLiteral("status"), status);
            record.insert(QStringLiteral("planAvailable"), planAvailable);
            record.insert(QStringLiteral("requiresUserJava"), requiresUserJava);
            record.insert(QStringLiteral("officialRuntimeAvailable"), officialRuntimeAvailable);
            record.insert(QStringLiteral("java"), javaFacet);
            record.insert(QStringLiteral("arguments"), argumentsFacet);
            record.insert(QStringLiteral("downloadItems"), downloadItemsFacet);
            record.insert(QStringLiteral("libraries"), librariesFacet);
            record.insert(QStringLiteral("assetIndex"), assetIndexFacet);
            record.insert(QStringLiteral("baseTargetStatus"),
                          baseKnown ? QJsonValue(baseStatus) : QJsonValue(QJsonValue::Null));
            record.insert(QStringLiteral("inputGaps"), inputGaps);
            record.insert(QStringLiteral("limitations"), limitations);
            record.insert(QStringLiteral("pendingReasons"), pendingReasons);
            record.insert(QStringLiteral("notes"), stringsToJson(notes));
            record.insert(QStringLiteral("evidence"),
                          attached ? QJsonValue(attachedEvidenceJson(*attached))
                                   : QJsonValue(QJsonValue::Null));
            componentStatusCounts[status] += 1;
            if (status == kStatusVerified) {
                componentVerified.append(QJsonObject{
                    {QStringLiteral("component"), definition.name},
                    {QStringLiteral("family"), definition.family},
                    {QStringLiteral("componentVersion"), definition.version},
                    {QStringLiteral("version"), definition.gameVersion},
                    {QStringLiteral("target"), target.id},
                    {QStringLiteral("javaMajor"), javaMajor},
                    {QStringLiteral("javaComponent"), javaComponent},
                    {QStringLiteral("runtimeMode"), runtimeMode},
                    {QStringLiteral("gameArchitecture"), gameArchitecture}});
            }
            components.append(record);
        }
    }

    // 清单外实验版单独记录：证据驱动；没有证据的目标只列为待验证。
    QVector<ExternalDef> externals = externalDefs();
    QHash<QString, QVector<int>> externalEvidenceByVersionTarget;
    for (int index = 0; index < ledger.records.size(); ++index) {
        const auto &record = ledger.records.at(index);
        if (record.kind != kKindExternal) continue;
        externalEvidenceByVersionTarget[pairKey(record.version, record.target)].append(index);
        const bool known = std::any_of(externals.cbegin(), externals.cend(),
                                       [&record](const ExternalDef &def) {
                                           return def.version == record.version;
                                       });
        if (!known) {
            externals.append({record.version, i18n::text("compat.check.external.category_ledger"),
                              i18n::text("compat.check.external.ledger_note")});
        }
    }
    QVector<QJsonObject> externalRecords;
    QMap<QString, int> externalStatusCounts;
    QJsonArray externalVerified;
    QHash<QString, QString> externalStatusByVersionTarget;
    auto preferStatus = [](const QString &current, const QString &candidate) {
        auto rank = [](const QString &status) {
            if (status == kStatusVerified) return 4;
            if (status == kStatusPending) return 3;
            if (status == kStatusLimitation) return 2;
            if (status == kStatusInputMissing) return 1;
            return 0;
        };
        return candidate.isEmpty() || rank(candidate) > rank(current) ? candidate : current;
    };
    for (const auto &definition : externals) {
        for (const auto &target : targets) {
            const auto records = externalEvidenceByVersionTarget.value(
                pairKey(definition.version, target.id));
            if (records.isEmpty()) {
                QJsonObject record;
                record.insert(QStringLiteral("key"),
                              QStringLiteral("catalog-external:%1|%2|unchecked")
                                  .arg(definition.version, target.id));
                record.insert(QStringLiteral("kind"), kKindExternal);
                record.insert(QStringLiteral("version"), definition.version);
                record.insert(QStringLiteral("category"), definition.category);
                record.insert(QStringLiteral("target"), target.id);
                record.insert(QStringLiteral("platform"), target.platform);
                record.insert(QStringLiteral("architecture"), target.architecture);
                record.insert(QStringLiteral("hostArchitecture"), target.hostArchitecture);
                record.insert(QStringLiteral("gameArchitecture"), target.hostArchitecture);
                record.insert(QStringLiteral("runtimeMode"), QStringLiteral("unknown"));
                record.insert(QStringLiteral("status"), kStatusPending);
                record.insert(QStringLiteral("planAvailable"), false);
                record.insert(QStringLiteral("requiresUserJava"), false);
                record.insert(QStringLiteral("officialRuntimeAvailable"), false);
                record.insert(QStringLiteral("java"), QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("arguments"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("downloadItems"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("libraries"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("assetIndex"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("inputGaps"), QJsonArray{});
                record.insert(QStringLiteral("limitations"), QJsonArray{});
                record.insert(QStringLiteral("pendingReasons"),
                              QJsonArray{reason(
                                  QStringLiteral("catalog-external-no-evidence"),
                                  i18n::text("compat.check.external.pending_note"))});
                record.insert(QStringLiteral("notes"), stringsToJson({definition.note}));
                record.insert(QStringLiteral("evidence"), QJsonValue::Null);
                externalStatusCounts[kStatusPending] += 1;
                externalStatusByVersionTarget.insert(pairKey(definition.version, target.id),
                                                     kStatusPending);
                externalRecords.append(record);
                continue;
            }
            for (const int evidenceIndex : records) {
                const auto &evidenceRecord = ledger.records.at(evidenceIndex);
                const auto key = evidenceRecord.key();
                consumedEvidence.insert(key);
                QJsonObject record;
                record.insert(QStringLiteral("key"), key);
                record.insert(QStringLiteral("kind"), kKindExternal);
                record.insert(QStringLiteral("version"), definition.version);
                record.insert(QStringLiteral("category"), definition.category);
                record.insert(QStringLiteral("target"), target.id);
                record.insert(QStringLiteral("platform"), target.platform);
                record.insert(QStringLiteral("architecture"), target.architecture);
                record.insert(QStringLiteral("hostArchitecture"), target.hostArchitecture);
                record.insert(QStringLiteral("gameArchitecture"), evidenceRecord.gameArchitecture);
                record.insert(QStringLiteral("runtimeMode"), evidenceRecord.runtimeMode);
                record.insert(QStringLiteral("status"), evidenceRecord.status);
                record.insert(QStringLiteral("planAvailable"),
                              evidenceRecord.status == kStatusVerified);
                record.insert(QStringLiteral("requiresUserJava"), false);
                record.insert(QStringLiteral("officialRuntimeAvailable"), false);
                QJsonObject javaFacet;
                QJsonObject requirement;
                requirement.insert(QStringLiteral("major"), evidenceRecord.javaMajor);
                requirement.insert(QStringLiteral("component"), evidenceRecord.javaComponent);
                requirement.insert(QStringLiteral("declared"), true);
                requirement.insert(QStringLiteral("basis"), QStringLiteral("evidence-recorded"));
                requirement.insert(QStringLiteral("architecture"),
                                   evidenceRecord.gameArchitecture);
                javaFacet.insert(QStringLiteral("checked"), false);
                javaFacet.insert(QStringLiteral("requirement"), requirement);
                javaFacet.insert(QStringLiteral("source"), QStringLiteral("evidence-recorded"));
                record.insert(QStringLiteral("java"), javaFacet);
                record.insert(QStringLiteral("arguments"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("downloadItems"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("libraries"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("assetIndex"),
                              QJsonObject{{QStringLiteral("checked"), false}});
                record.insert(QStringLiteral("inputGaps"), QJsonArray{});
                QJsonArray limitations;
                QJsonArray pendingReasons;
                if (evidenceRecord.status == kStatusLimitation
                    && !evidenceRecord.evidence.limitation.isEmpty()) {
                    limitations = appendReason(limitations, QStringLiteral("recorded-limitation"),
                                               evidenceRecord.evidence.limitation,
                                               evidenceRecord.evidence.alternative);
                }
                if (evidenceRecord.status == kStatusPending) {
                    pendingReasons = appendReason(
                        pendingReasons, QStringLiteral("recorded-pending"),
                        evidenceRecord.evidence.observation.isEmpty()
                            ? i18n::text("compat.check.pending_ledger_note")
                            : evidenceRecord.evidence.observation);
                }
                record.insert(QStringLiteral("limitations"), limitations);
                record.insert(QStringLiteral("pendingReasons"), pendingReasons);
                record.insert(QStringLiteral("notes"), stringsToJson({definition.note}));
                record.insert(QStringLiteral("evidence"), attachedEvidenceJson(evidenceRecord));
                externalStatusCounts[evidenceRecord.status] += 1;
                const auto pair = pairKey(definition.version, target.id);
                externalStatusByVersionTarget.insert(
                    pair, preferStatus(externalStatusByVersionTarget.value(pair),
                                       evidenceRecord.status));
                if (evidenceRecord.status == kStatusVerified) {
                    externalVerified.append(QJsonObject{
                        {QStringLiteral("version"), definition.version},
                        {QStringLiteral("target"), target.id},
                        {QStringLiteral("javaMajor"), evidenceRecord.javaMajor},
                        {QStringLiteral("javaComponent"), evidenceRecord.javaComponent},
                        {QStringLiteral("runtimeMode"), evidenceRecord.runtimeMode},
                        {QStringLiteral("gameArchitecture"), evidenceRecord.gameArchitecture}});
                }
                externalRecords.append(record);
            }
        }
    }

    // 按状态与目标汇总 5616 条组合，供摘要与测试直接核对。
    auto emptyStatusCounts = []() {
        QMap<QString, int> counts;
        counts.insert(kStatusVerified, 0);
        counts.insert(kStatusPending, 0);
        counts.insert(kStatusLimitation, 0);
        counts.insert(kStatusInputMissing, 0);
        return counts;
    };
    QMap<QString, int> matrixStatusCounts = emptyStatusCounts();
    QMap<QString, QMap<QString, int>> byTargetStatus;
    QMap<QString, int> byTargetPlanAvailable;
    QMap<QString, int> byTargetRequiresUserJava;
    QMap<QString, int> byTargetOfficialJava;
    QMap<QString, int> byTargetNativeMissing;
    QMap<QString, int> byTargetTranslationUnconfirmed;
    QMap<QString, int> limitationCodes;
    QMap<QString, int> pendingReasonCodes;
    QMap<QString, int> inputGapCodes;
    QJsonArray verifiedMatrix;
    for (const auto &target : targets) {
        byTargetStatus.insert(target.id, emptyStatusCounts());
        byTargetPlanAvailable.insert(target.id, 0);
        byTargetRequiresUserJava.insert(target.id, 0);
        byTargetOfficialJava.insert(target.id, 0);
        byTargetNativeMissing.insert(target.id, 0);
        byTargetTranslationUnconfirmed.insert(target.id, 0);
    }
    for (const auto &record : matrix) {
        const auto status = record.value(QStringLiteral("status")).toString();
        const auto targetId = record.value(QStringLiteral("target")).toString();
        matrixStatusCounts[status] += 1;
        byTargetStatus[targetId][status] += 1;
        if (record.value(QStringLiteral("planAvailable")).toBool()) byTargetPlanAvailable[targetId] += 1;
        if (record.value(QStringLiteral("requiresUserJava")).toBool())
            byTargetRequiresUserJava[targetId] += 1;
        if (record.value(QStringLiteral("officialRuntimeAvailable")).toBool())
            byTargetOfficialJava[targetId] += 1;
        const auto libraries = record.value(QStringLiteral("libraries")).toObject();
        if (!libraries.value(QStringLiteral("missingFamilies")).toArray().isEmpty())
            byTargetNativeMissing[targetId] += 1;
        bool translationUnconfirmed = false;
        for (const auto &value : record.value(QStringLiteral("pendingReasons")).toArray()) {
            const auto code = value.toObject().value(QStringLiteral("code")).toString();
            bump(pendingReasonCodes, code);
            if (code == QStringLiteral("translation-unconfirmed")) translationUnconfirmed = true;
        }
        if (translationUnconfirmed) byTargetTranslationUnconfirmed[targetId] += 1;
        for (const auto &value : record.value(QStringLiteral("limitations")).toArray())
            bump(limitationCodes, value.toObject().value(QStringLiteral("code")).toString());
        for (const auto &value : record.value(QStringLiteral("inputGaps")).toArray())
            bump(inputGapCodes, value.toObject().value(QStringLiteral("code")).toString());
        if (status == kStatusVerified) {
            const auto requirement = record.value(QStringLiteral("java")).toObject()
                                         .value(QStringLiteral("requirement")).toObject();
            verifiedMatrix.append(QJsonObject{
                {QStringLiteral("version"), record.value(QStringLiteral("version"))},
                {QStringLiteral("target"), targetId},
                {QStringLiteral("javaMajor"), requirement.value(QStringLiteral("major"))},
                {QStringLiteral("javaComponent"), requirement.value(QStringLiteral("component"))},
                {QStringLiteral("runtimeMode"), record.value(QStringLiteral("runtimeMode"))},
                {QStringLiteral("gameArchitecture"),
                 record.value(QStringLiteral("gameArchitecture"))}});
        }
    }

    QJsonObject byTarget;
    for (const auto &target : targets) {
        QJsonObject targetObject;
        targetObject.insert(QStringLiteral("total"), manifest.versions.size());
        targetObject.insert(QStringLiteral("byStatus"), countersToJson(byTargetStatus.value(target.id)));
        targetObject.insert(QStringLiteral("planAvailable"), byTargetPlanAvailable.value(target.id));
        targetObject.insert(QStringLiteral("requiresUserJava"),
                            byTargetRequiresUserJava.value(target.id));
        targetObject.insert(QStringLiteral("officialRuntimeAvailable"),
                            byTargetOfficialJava.value(target.id));
        targetObject.insert(QStringLiteral("nativeLibrariesMissing"),
                            byTargetNativeMissing.value(target.id));
        targetObject.insert(QStringLiteral("translationUnconfirmed"),
                            byTargetTranslationUnconfirmed.value(target.id));
        byTarget.insert(target.id, targetObject);
    }

    // 代表样例：从同一批记录读取各目标状态，明确还缺哪些实机证据。
    QVector<QJsonObject> samples;
    QHash<QString, QJsonObject> matrixLookup;
    for (const auto &record : matrix) {
        matrixLookup.insert(pairKey(record.value(QStringLiteral("version")).toString(),
                                    record.value(QStringLiteral("target")).toString()),
                            record);
    }
    for (const auto &definition : sampleDefs()) {
        QJsonObject sample;
        sample.insert(QStringLiteral("id"), definition.version);
        sample.insert(QStringLiteral("category"), definition.category);
        sample.insert(QStringLiteral("reason"), definition.reason);
        sample.insert(QStringLiteral("inOfficialCatalog"), !definition.external);
        sample.insert(QStringLiteral("external"), definition.external);
        QJsonObject targetStatuses;
        QStringList verifiedTargets;
        QStringList pendingTargets;
        QStringList limitationTargets;
        QStringList inputMissingTargets;
        bool present = false;
        QString type = definition.external ? QStringLiteral("catalog-external") : QString();
        int javaMajor = 0;
        QString javaComponent;
        QString argumentStyle;
        QStringList pendingReasons;
        for (const auto &target : targets) {
            QString status;
            if (definition.external) {
                type = QStringLiteral("catalog-external");
                const auto pair = pairKey(definition.version, target.id);
                status = externalStatusByVersionTarget.value(pair);
                if (status.isEmpty()) status = kStatusPending;
                present = present || externalStatusByVersionTarget.contains(pair);
                for (const auto &record : externalRecords) {
                    if (record.value(QStringLiteral("version")).toString() != definition.version
                        || record.value(QStringLiteral("target")).toString() != target.id)
                        continue;
                    present = true;
                    const auto requirement = record.value(QStringLiteral("java")).toObject()
                                                 .value(QStringLiteral("requirement")).toObject();
                    if (javaMajor <= 0)
                        javaMajor = requirement.value(QStringLiteral("major")).toInt();
                    if (javaComponent.isEmpty())
                        javaComponent = requirement.value(QStringLiteral("component")).toString();
                }
            } else {
                const auto pair = pairKey(definition.version, target.id);
                const auto found = matrixLookup.constFind(pair);
                if (found == matrixLookup.constEnd()) {
                    status = kStatusInputMissing;
                    pendingTargets << target.id;
                } else {
                    present = true;
                    const auto &record = found.value();
                    status = record.value(QStringLiteral("status")).toString();
                    if (target.id == QStringLiteral("linux-amd64")) {
                        type = record.value(QStringLiteral("versionType")).toString();
                        const auto requirement = record.value(QStringLiteral("java")).toObject()
                                                     .value(QStringLiteral("requirement")).toObject();
                        javaMajor = requirement.value(QStringLiteral("major")).toInt();
                        javaComponent = requirement.value(QStringLiteral("component")).toString();
                        argumentStyle = record.value(QStringLiteral("arguments")).toObject()
                                            .value(QStringLiteral("style")).toString();
                    }
                    for (const auto &value : record.value(QStringLiteral("pendingReasons")).toArray()) {
                        const auto code = value.toObject().value(QStringLiteral("code")).toString();
                        if (code == QStringLiteral("translation-unconfirmed")
                            && !pendingReasons.contains(code))
                            pendingReasons << code;
                        if (code == QStringLiteral("catalog-external-no-evidence")
                            || code == QStringLiteral("component-evidence-missing"))
                            continue;
                    }
                }
            }
            targetStatuses.insert(target.id, status);
            if (status == kStatusVerified) verifiedTargets << target.id;
            else if (status == kStatusPending) pendingTargets << target.id;
            else if (status == kStatusLimitation) limitationTargets << target.id;
            else if (status == kStatusInputMissing) inputMissingTargets << target.id;
        }
        sample.insert(QStringLiteral("present"), present);
        sample.insert(QStringLiteral("type"), type);
        sample.insert(QStringLiteral("javaMajor"), javaMajor);
        sample.insert(QStringLiteral("javaComponent"), javaComponent);
        sample.insert(QStringLiteral("argumentStyle"), argumentStyle);
        sample.insert(QStringLiteral("targetStatuses"), targetStatuses);
        sample.insert(QStringLiteral("verifiedTargets"), stringsToJson(verifiedTargets));
        sample.insert(QStringLiteral("pendingTargets"), stringsToJson(pendingTargets));
        sample.insert(QStringLiteral("limitationTargets"), stringsToJson(limitationTargets));
        sample.insert(QStringLiteral("inputMissingTargets"), stringsToJson(inputMissingTargets));
        sample.insert(QStringLiteral("lacksRealEvidence"), stringsToJson([&]() {
                          QStringList values;
                          for (const auto &target : targets) {
                              const auto status = targetStatuses.value(target.id).toString();
                              if (status != kStatusVerified) values << target.id;
                          }
                          return values;
                      }()));
        samples.append(sample);
    }

    // 未能精确匹配当前方案/组件的台账记录：保留警告，不静默丢弃证据。
    QJsonArray evidenceWarnings;
    QHash<QString, QJsonObject> matrixByVersionTargetFull;
    for (const auto &record : matrix) {
        matrixByVersionTargetFull.insert(
            pairKey(record.value(QStringLiteral("version")).toString(),
                    record.value(QStringLiteral("target")).toString()),
            record);
    }
    QVector<int> unmatched;
    for (int index = 0; index < ledger.records.size(); ++index) {
        if (!consumedEvidence.contains(ledger.records.at(index).key())) unmatched.append(index);
    }
    std::sort(unmatched.begin(), unmatched.end(), [&ledger](int left, int right) {
        return ledger.records.at(left).key() < ledger.records.at(right).key();
    });
    for (const int index : unmatched) {
        const auto &record = ledger.records.at(index);
        QString code = QStringLiteral("unmatched");
        QString detail;
        if (record.kind == kKindVanilla || record.kind == kKindComponent) {
            const auto found = matrixByVersionTargetFull.constFind(
                pairKey(record.version, record.target));
            if (found != matrixByVersionTargetFull.constEnd()
                && found.value().value(QStringLiteral("kind")).toString() == kKindVanilla) {
                const auto planned = found.value();
                const auto requirement = planned.value(QStringLiteral("java")).toObject()
                                             .value(QStringLiteral("requirement")).toObject();
                const auto plannedMajor = requirement.value(QStringLiteral("major")).toInt();
                const auto plannedComponent =
                    requirement.value(QStringLiteral("component")).toString();
                const auto plannedMode =
                    planned.value(QStringLiteral("runtimeMode")).toString();
                const auto plannedArch =
                    planned.value(QStringLiteral("gameArchitecture")).toString();
                if (plannedMajor != record.javaMajor
                    || plannedComponent != record.javaComponent) {
                    code = QStringLiteral("java-mismatch");
                    detail = i18n::text("compat.check.evidence.java_mismatch")
                                 .arg(record.javaMajor)
                                 .arg(record.javaComponent)
                                 .arg(plannedMajor)
                                 .arg(plannedComponent);
                } else if (plannedMode != record.runtimeMode
                           || plannedArch != record.gameArchitecture) {
                    code = QStringLiteral("architecture-or-runtime-mismatch");
                    detail = i18n::text("compat.check.evidence.runtime_mode_mismatch")
                                 .arg(record.runtimeMode, record.gameArchitecture,
                                      plannedMode, plannedArch);
                } else {
                    code = QStringLiteral("not-attached");
                    detail = i18n::text("compat.check.evidence.key_unconsumed");
                }
            } else {
                if (record.kind == kKindComponent) {
                    code = QStringLiteral("no-matching-component");
                    detail = i18n::text("compat.check.evidence.component_combo_missing")
                                 .arg(record.componentName, record.componentVersion,
                                      record.version, record.target);
                } else {
                    code = QStringLiteral("no-matching-version-or-target");
                    detail = i18n::text("compat.check.evidence.version_target_missing")
                                 .arg(record.version, record.target);
                }
            }
        }
        QJsonObject warning;
        warning.insert(QStringLiteral("key"), record.key());
        warning.insert(QStringLiteral("kind"), record.kind);
        warning.insert(QStringLiteral("version"), record.version);
        warning.insert(QStringLiteral("target"), record.target);
        warning.insert(QStringLiteral("status"), record.status);
        warning.insert(QStringLiteral("reason"), code);
        warning.insert(QStringLiteral("detail"), detail);
        evidenceWarnings.append(warning);
    }

    // 输入完整性与校验结果。
    QJsonObject inputsMetadata;
    inputsMetadata.insert(QStringLiteral("total"), metadataStats.value(QStringLiteral("total")));
    inputsMetadata.insert(QStringLiteral("verified"), metadataStats.value(QStringLiteral("verified")));
    inputsMetadata.insert(QStringLiteral("sha1Mismatch"),
                          metadataStats.value(QStringLiteral("sha1Mismatch")));
    inputsMetadata.insert(QStringLiteral("missing"), metadataStats.value(QStringLiteral("missing")));
    inputsMetadata.insert(QStringLiteral("jsonInvalid"),
                          metadataStats.value(QStringLiteral("jsonInvalid")));
    inputsMetadata.insert(QStringLiteral("idMismatch"),
                          metadataStats.value(QStringLiteral("idMismatch")));
    inputsMetadata.insert(QStringLiteral("bytes"), metadataStats.value(QStringLiteral("bytes")));

    QJsonObject inputsDownloadItems;
    inputsDownloadItems.insert(QStringLiteral("libraryFiles"),
                               downloadStats.value(QStringLiteral("libraryFiles")));
    inputsDownloadItems.insert(QStringLiteral("classifierFiles"),
                               downloadStats.value(QStringLiteral("classifierFiles")));
    inputsDownloadItems.insert(QStringLiteral("loggingConfigs"),
                               downloadStats.value(QStringLiteral("loggingConfigs")));
    inputsDownloadItems.insert(QStringLiteral("invalidFiles"),
                               downloadStats.value(QStringLiteral("invalidFiles")));
    inputsDownloadItems.insert(QStringLiteral("note"), i18n::text("compat.check.report.download_items_note"));
    QJsonObject inputsAsset;
    inputsAsset.insert(QStringLiteral("declaredReferences"),
                       assetStats.value(QStringLiteral("declaredReferences")));
    inputsAsset.insert(QStringLiteral("uniqueDeclared"),
                       assetStats.value(QStringLiteral("uniqueDeclared")));
    inputsAsset.insert(QStringLiteral("present"), assetStats.value(QStringLiteral("present")));
    inputsAsset.insert(QStringLiteral("verified"), assetStats.value(QStringLiteral("verified")));
    inputsAsset.insert(QStringLiteral("failed"), assetStats.value(QStringLiteral("failed")));
    inputsAsset.insert(QStringLiteral("bytes"), assetStats.value(QStringLiteral("bytes")));

    ensureJavaCatalog(&aux, options);
    QJsonObject inputsJava;
    inputsJava.insert(QStringLiteral("path"), aux.javaPath);
    inputsJava.insert(QStringLiteral("present"), aux.javaPresent);
    inputsJava.insert(QStringLiteral("ok"), aux.javaOk);
    inputsJava.insert(QStringLiteral("sha1"), aux.javaSha1);
    inputsJava.insert(QStringLiteral("sha256"), aux.javaSha256);
    inputsJava.insert(QStringLiteral("bytes"), aux.javaBytes);
    inputsJava.insert(QStringLiteral("error"), aux.javaError);
    QStringList platformKeys;
    if (aux.javaOk) {
        for (auto it = aux.javaRoot.constBegin(); it != aux.javaRoot.constEnd(); ++it)
            platformKeys << it.key();
        platformKeys.sort();
    }
    inputsJava.insert(QStringLiteral("platformKeys"), stringsToJson(platformKeys));
    inputsJava.insert(QStringLiteral("summarySha1"), aux.javaSummarySha1);
    const QJsonValue summaryMatches = (aux.javaOk && !aux.javaSummaryAllJsonSha1.isEmpty())
        ? QJsonValue(aux.javaSummaryAllJsonSha1.compare(aux.javaSha1, Qt::CaseInsensitive) == 0)
        : QJsonValue(QJsonValue::Null);
    inputsJava.insert(QStringLiteral("matchesSummary"), summaryMatches);

    QJsonObject inputsAux;
    inputsAux.insert(QStringLiteral("directory"), aux.directory);
    inputsAux.insert(QStringLiteral("given"), aux.given);
    inputsAux.insert(QStringLiteral("urlToLocalPath"), aux.urlToLocalPath);
    inputsAux.insert(QStringLiteral("urlToLocalPresent"), aux.urlToLocalPresent);
    inputsAux.insert(QStringLiteral("urlToLocalOk"), aux.urlToLocalOk);
    inputsAux.insert(QStringLiteral("urlToLocalSha1"), aux.urlToLocalSha1);
    inputsAux.insert(QStringLiteral("urlToLocalError"), aux.urlToLocalError);
    inputsAux.insert(QStringLiteral("urlToLocalEntries"), aux.urlToLocal.size());
    inputsAux.insert(QStringLiteral("assetIndexMapPath"), aux.assetIndexMapPath);
    inputsAux.insert(QStringLiteral("assetIndexMapPresent"), aux.assetIndexMapPresent);
    inputsAux.insert(QStringLiteral("assetIndexMapOk"), aux.assetIndexMapOk);
    inputsAux.insert(QStringLiteral("assetIndexMapSha1"), aux.assetIndexMapSha1);
    inputsAux.insert(QStringLiteral("assetIndexMapError"), aux.assetIndexMapError);
    inputsAux.insert(QStringLiteral("javaSummaryPath"), aux.javaSummaryPath);
    inputsAux.insert(QStringLiteral("javaSummaryPresent"), aux.javaSummaryPresent);
    inputsAux.insert(QStringLiteral("javaSummaryOk"), aux.javaSummaryOk);
    inputsAux.insert(QStringLiteral("javaSummarySha1"), aux.javaSummarySha1);
    inputsAux.insert(QStringLiteral("javaSummaryError"), aux.javaSummaryError);

    QJsonObject inputsEvidence;
    inputsEvidence.insert(QStringLiteral("path"), options.evidencePath);
    inputsEvidence.insert(QStringLiteral("present"), ledger.exists);
    inputsEvidence.insert(QStringLiteral("sha1"), ledger.sha1);
    inputsEvidence.insert(QStringLiteral("sha256"), ledger.sha256);
    inputsEvidence.insert(QStringLiteral("records"), ledger.records.size());

    QJsonObject limits;
    limits.insert(QStringLiteral("maxVersions"), options.maxVersions);
    limits.insert(QStringLiteral("maxManifestBytes"), options.maxManifestBytes);
    limits.insert(QStringLiteral("maxMetadataBytes"), options.maxMetadataBytes);
    limits.insert(QStringLiteral("maxAssetIndexBytes"), options.maxAssetIndexBytes);
    limits.insert(QStringLiteral("maxJavaCatalogBytes"), options.maxJavaCatalogBytes);
    limits.insert(QStringLiteral("maxAuxMappingBytes"), options.maxAuxMappingBytes);
    limits.insert(QStringLiteral("maxEvidenceBytes"), options.maxEvidenceBytes);

    const auto attachedCount = consumedEvidence.size();
    const auto unmatchedCount = unmatched.size();

    QJsonObject report;
    report.insert(QStringLiteral("schema"), kReportSchema);
    report.insert(QStringLiteral("generatedAt"), generatedAt);
    report.insert(QStringLiteral("readOnly"), true);
    report.insert(QStringLiteral("scope"), i18n::text("compat.check.report.scope"));
    report.insert(QStringLiteral("notes"), stringsToJson({
        i18n::text("compat.check.report.note.version_ids"),
        i18n::text("compat.check.report.note.status_source"),
        i18n::text("compat.check.report.note.java_and_native"),
        i18n::text("compat.check.report.note.component_scope"),
        i18n::text("compat.check.report.note.external")}));

    QJsonObject manifestObject;
    manifestObject.insert(QStringLiteral("path"), manifestPath);
    manifestObject.insert(QStringLiteral("sha1"), manifest.sha1);
    manifestObject.insert(QStringLiteral("sha256"), manifest.sha256);
    manifestObject.insert(QStringLiteral("bytes"), manifest.bytes.size());
    manifestObject.insert(QStringLiteral("versionCount"), manifest.versions.size());
    manifestObject.insert(QStringLiteral("typeCounts"), countersToJson(manifest.typeCounts));
    manifestObject.insert(QStringLiteral("latest"),
                          QJsonObject{{QStringLiteral("release"), manifest.latestRelease},
                                      {QStringLiteral("snapshot"), manifest.latestSnapshot}});
    manifestObject.insert(QStringLiteral("fetchedAt"), fetchedAt);
    manifestObject.insert(QStringLiteral("fetchedAtSource"), fetchedAtSource);
    manifestObject.insert(QStringLiteral("snapshotCompletedAt"), snapshotCompletedAt);
    manifestObject.insert(QStringLiteral("liveManifestCheckedAt"), liveManifestCheckedAt);
    QJsonObject indexObject;
    indexObject.insert(QStringLiteral("path"), indexPath);
    indexObject.insert(QStringLiteral("present"), catalogIndex.present);
    indexObject.insert(QStringLiteral("ok"), catalogIndex.ok);
    indexObject.insert(QStringLiteral("error"), catalogIndex.error);
    indexObject.insert(QStringLiteral("sha1"), catalogIndex.sha1);
    indexObject.insert(QStringLiteral("sha256"), catalogIndex.sha256);
    indexObject.insert(QStringLiteral("generatedAt"),
                       catalogIndex.root.value(QStringLiteral("generated_at")).toString());
    indexObject.insert(QStringLiteral("matchesFrozenManifest"), indexMatches);
    manifestObject.insert(QStringLiteral("catalogIndex"), indexObject);
    QJsonObject snapshotObject;
    snapshotObject.insert(QStringLiteral("path"), snapshotPath);
    snapshotObject.insert(QStringLiteral("present"), catalogSnapshot.present);
    snapshotObject.insert(QStringLiteral("ok"), catalogSnapshot.ok);
    snapshotObject.insert(QStringLiteral("error"), catalogSnapshot.error);
    snapshotObject.insert(QStringLiteral("sha1"), catalogSnapshot.sha1);
    snapshotObject.insert(QStringLiteral("sha256"), catalogSnapshot.sha256);
    snapshotObject.insert(QStringLiteral("generatedAt"),
                          catalogSnapshot.root.value(QStringLiteral("generated_at")).toString());
    snapshotObject.insert(QStringLiteral("matchesFrozenManifest"), snapshotMatches);
    manifestObject.insert(QStringLiteral("catalogSnapshot"), snapshotObject);
    QJsonArray manifestVersions;
    QStringList spaceIds;
    for (const auto &entry : manifest.versions) {
        QJsonObject version;
        version.insert(QStringLiteral("id"), entry.id);
        version.insert(QStringLiteral("type"), entry.type);
        version.insert(QStringLiteral("sha1"), entry.sha1);
        version.insert(QStringLiteral("time"), entry.time);
        version.insert(QStringLiteral("releaseTime"), entry.releaseTime);
        if (entry.complianceLevel >= 0)
            version.insert(QStringLiteral("complianceLevel"), entry.complianceLevel);
        manifestVersions.append(version);
        if (entry.id.contains(QLatin1Char(' ')) || entry.id.contains(QLatin1Char('+')))
            spaceIds << entry.id;
    }
    manifestObject.insert(QStringLiteral("versions"), manifestVersions);
    manifestObject.insert(QStringLiteral("specialIds"), stringsToJson(spaceIds));
    report.insert(QStringLiteral("manifest"), manifestObject);

    QJsonObject inputs;
    inputs.insert(QStringLiteral("metadata"), inputsMetadata);
    inputs.insert(QStringLiteral("downloadItems"), inputsDownloadItems);
    inputs.insert(QStringLiteral("assetIndexes"), inputsAsset);
    inputs.insert(QStringLiteral("javaCatalog"), inputsJava);
    inputs.insert(QStringLiteral("aux"), inputsAux);
    inputs.insert(QStringLiteral("evidence"), inputsEvidence);
    inputs.insert(QStringLiteral("limits"), limits);
    report.insert(QStringLiteral("inputs"), inputs);

    QJsonArray targetArray;
    for (const auto &target : targets) {
        QJsonObject object;
        object.insert(QStringLiteral("id"), target.id);
        object.insert(QStringLiteral("displayName"), target.displayName);
        object.insert(QStringLiteral("platform"), target.platform);
        object.insert(QStringLiteral("architecture"), target.architecture);
        object.insert(QStringLiteral("hostArchitecture"), target.hostArchitecture);
        targetArray.append(object);
    }
    report.insert(QStringLiteral("targets"), targetArray);

    QJsonObject totals;
    totals.insert(QStringLiteral("officialVersions"), manifest.versions.size());
    totals.insert(QStringLiteral("targets"), targets.size());
    totals.insert(QStringLiteral("combinations"), expectedCombinations);
    totals.insert(QStringLiteral("matrixRecords"), matrix.size());
    totals.insert(QStringLiteral("byStatus"), countersToJson(matrixStatusCounts));
    totals.insert(QStringLiteral("byTarget"), byTarget);
    totals.insert(QStringLiteral("limitationCodes"), countersToJson(limitationCodes));
    totals.insert(QStringLiteral("pendingReasonCodes"), countersToJson(pendingReasonCodes));
    totals.insert(QStringLiteral("inputGapCodes"), countersToJson(inputGapCodes));
    totals.insert(QStringLiteral("verifiedMatrix"), verifiedMatrix);
    QJsonObject componentTotals;
    componentTotals.insert(QStringLiteral("definitions"), componentDefs().size());
    componentTotals.insert(QStringLiteral("records"), components.size());
    componentTotals.insert(QStringLiteral("byStatus"), countersToJson(componentStatusCounts));
    componentTotals.insert(QStringLiteral("verified"), componentVerified);
    totals.insert(QStringLiteral("components"), componentTotals);
    QJsonObject externalTotals;
    externalTotals.insert(QStringLiteral("definitions"), externals.size());
    externalTotals.insert(QStringLiteral("records"), externalRecords.size());
    externalTotals.insert(QStringLiteral("byStatus"), countersToJson(externalStatusCounts));
    externalTotals.insert(QStringLiteral("verified"), externalVerified);
    totals.insert(QStringLiteral("catalogExternal"), externalTotals);
    QJsonObject evidenceTotals;
    evidenceTotals.insert(QStringLiteral("records"), ledger.records.size());
    evidenceTotals.insert(QStringLiteral("attached"), attachedCount);
    evidenceTotals.insert(QStringLiteral("unmatched"), unmatchedCount);
    totals.insert(QStringLiteral("evidence"), evidenceTotals);
    totals.insert(QStringLiteral("samples"), samples.size());
    report.insert(QStringLiteral("totals"), totals);
    report.insert(QStringLiteral("completeness"), completeness);

    QJsonArray componentArray;
    for (const auto &record : components) componentArray.append(record);
    report.insert(QStringLiteral("components"), componentArray);
    QJsonArray externalArray;
    for (const auto &record : externalRecords) externalArray.append(record);
    report.insert(QStringLiteral("catalogExternal"), externalArray);
    QJsonArray sampleArray;
    for (const auto &sample : samples) sampleArray.append(sample);
    report.insert(QStringLiteral("samples"), sampleArray);
    report.insert(QStringLiteral("evidenceWarnings"), evidenceWarnings);
    QJsonArray recordArray;
    for (const auto &record : matrix) recordArray.append(record);
    report.insert(QStringLiteral("records"), recordArray);

    // 简明准确摘要：总数、各目标状态、已知限制/缺件与已实测组合。
    QStringList lines;
    lines << i18n::text("compat.check.summary.title");
    QStringList typeParts;
    for (auto it = manifest.typeCounts.constBegin(); it != manifest.typeCounts.constEnd(); ++it)
        typeParts << QStringLiteral("%1 %2").arg(it.key()).arg(it.value());
    lines << i18n::text("compat.check.summary.manifest")
                 .arg(QString::number(manifest.versions.size()),
                      typeParts.join(QStringLiteral(" / ")),
                      fetchedAt.isEmpty() ? i18n::text("compat.check.word.unknown") : fetchedAt, manifest.sha1);
    lines << i18n::text("compat.check.summary.inputs")
                 .arg(QString::number(metadataStats.value(QStringLiteral("verified"))),
                      QString::number(manifest.versions.size()),
                      QString::number(assetStats.value(QStringLiteral("verified"))),
                      QString::number(assetStats.value(QStringLiteral("uniqueDeclared"))),
                      aux.javaOk ? i18n::text("compat.check.word.loaded") : i18n::text("compat.check.word.missing_or_invalid"),
                      QString::number(ledger.records.size()));
    lines << i18n::text("compat.check.summary.combinations")
                 .arg(QString::number(targets.size()), QString::number(manifest.versions.size()),
                      QString::number(matrix.size()), QString::number(recordKeys.size()),
                      QString::number(missingPairs.size()),
                      QString::number(duplicateKeys.size() + duplicatePairs.size()),
                      completenessOk ? i18n::text("compat.check.word.passed") : i18n::text("compat.check.word.failed"));
    QStringList statusLine;
    for (const auto &status : {kStatusPending, kStatusLimitation, kStatusInputMissing,
                               kStatusVerified})
        statusLine << QStringLiteral("%1 %2")
                          .arg(statusZh(status))
                          .arg(matrixStatusCounts.value(status));
    lines << i18n::text("compat.check.summary.status").arg(statusLine.join(i18n::text("compat.check.list.separator_semicolon")));
    for (const auto &target : targets) {
        const auto &counts = byTargetStatus.value(target.id);
        lines << i18n::text("compat.check.summary.target_line")
                     .arg(target.displayName, QString::number(counts.value(kStatusPending)),
                          QString::number(counts.value(kStatusLimitation)),
                          QString::number(counts.value(kStatusInputMissing)),
                          QString::number(counts.value(kStatusVerified)),
                          QString::number(byTargetPlanAvailable.value(target.id)),
                          QString::number(byTargetRequiresUserJava.value(target.id)),
                          QString::number(byTargetOfficialJava.value(target.id)));
    }
    if (!limitationCodes.isEmpty()) {
        QStringList parts;
        for (auto it = limitationCodes.constBegin(); it != limitationCodes.constEnd(); ++it)
            parts << QStringLiteral("%1=%2").arg(it.key()).arg(it.value());
        lines << i18n::text("compat.check.summary.limitation_code_counts")
                     .arg(parts.join(i18n::text("compat.check.list.separator_comma")));
    }
    if (!pendingReasonCodes.isEmpty()) {
        QStringList parts;
        for (auto it = pendingReasonCodes.constBegin(); it != pendingReasonCodes.constEnd(); ++it)
            parts << QStringLiteral("%1=%2").arg(it.key()).arg(it.value());
        lines << i18n::text("compat.check.summary.pending_code_counts")
                     .arg(parts.join(i18n::text("compat.check.list.separator_comma")));
    }
    if (!inputGapCodes.isEmpty()) {
        QStringList parts;
        for (auto it = inputGapCodes.constBegin(); it != inputGapCodes.constEnd(); ++it)
            parts << QStringLiteral("%1=%2").arg(it.key()).arg(it.value());
        lines << i18n::text("compat.check.summary.input_gap_code_counts")
                     .arg(parts.join(i18n::text("compat.check.list.separator_comma")));
    }
    auto describeVerified = [](const QJsonArray &array) {
        QStringList values;
        for (const auto &value : array) {
            const auto object = value.toObject();
            values << i18n::text("compat.check.summary.verified_item")
                          .arg(object.value(QStringLiteral("version")).toString(),
                               object.value(QStringLiteral("target")).toString())
                          .arg(QString::number(object.value(QStringLiteral("javaMajor")).toInt()))
                          .arg(object.value(QStringLiteral("javaComponent")).toString(),
                               object.value(QStringLiteral("runtimeMode")).toString());
        }
        return values.join(i18n::text("compat.check.list.separator_semicolon"));
    };
    lines << i18n::text("compat.check.summary.verified_vanilla")
                 .arg(QString::number(verifiedMatrix.size()),
                      verifiedMatrix.isEmpty() ? i18n::text("compat.check.word.none")
                                               : describeVerified(verifiedMatrix));
    QStringList componentSummary;
    for (const auto &value : componentVerified) {
        const auto object = value.toObject();
        componentSummary << i18n::text("compat.check.summary.component_item")
                                .arg(object.value(QStringLiteral("component")).toString(),
                                     object.value(QStringLiteral("componentVersion")).toString(),
                                     object.value(QStringLiteral("version")).toString(),
                                     object.value(QStringLiteral("target")).toString())
                                .arg(QString::number(
                                    object.value(QStringLiteral("javaMajor")).toInt()))
                                .arg(object.value(QStringLiteral("javaComponent")).toString());
    }
    lines << i18n::text("compat.check.summary.components")
                 .arg(QString::number(components.size()),
                      QString::number(componentDefs().size()),
                      QString::number(componentVerified.size()),
                      componentSummary.isEmpty() ? i18n::text("compat.check.word.none")
                                                 : componentSummary.join(i18n::text("compat.check.list.separator_semicolon")));
    QStringList externalSummary;
    for (const auto &value : externalVerified) {
        const auto object = value.toObject();
        externalSummary << i18n::text("compat.check.summary.external_item")
                               .arg(object.value(QStringLiteral("version")).toString(),
                                    object.value(QStringLiteral("target")).toString())
                               .arg(QString::number(
                                   object.value(QStringLiteral("javaMajor")).toInt()))
                               .arg(object.value(QStringLiteral("javaComponent")).toString());
    }
    lines << i18n::text("compat.check.summary.external")
                 .arg(QString::number(externals.size()),
                      QString::number(externalRecords.size()),
                      externalSummary.isEmpty() ? i18n::text("compat.check.word.none")
                                                : externalSummary.join(i18n::text("compat.check.list.separator_semicolon")),
                      QString::number(manifest.versions.size()));
    lines << i18n::text("compat.check.summary.samples")
                 .arg(QString::number(samples.size()));
    lines << i18n::text("compat.check.summary.evidence")
                 .arg(QString::number(ledger.records.size()),
                      QString::number(attachedCount), QString::number(unmatchedCount));

    result.ok = true;
    result.report = report;
    result.summary = lines.join(QLatin1Char('\n'));
    return result;
}
