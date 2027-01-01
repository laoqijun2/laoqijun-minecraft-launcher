#include "lwjglcomponents.h"

#include "i18n.h"

#include "gameruntime.h"
#include "legacy.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonValue>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QVector>

#include <algorithm>

namespace components {
namespace {

// 只有这两个 group 属于 LWJGL：org.lwjgl 是 LWJGL 3，org.lwjgl.lwjgl 是 LWJGL 2。
bool isLwjglGroup(const QString &group)
{
    return group == QStringLiteral("org.lwjgl") || group == QStringLiteral("org.lwjgl.lwjgl");
}

struct LwjglEntry {
    QJsonObject json;
    QString family;  // group:artifact
    QString version; // name 的第三段（含 -mojang / +legacyfabric 等后缀）
};

LwjglEntry entryFor(const QJsonObject &library)
{
    LwjglEntry entry;
    const auto parts = library.value(QStringLiteral("name")).toString().split(':');
    if (parts.size() < 3 || !isLwjglGroup(parts.at(0))) return entry;
    entry.json = library;
    entry.family = parts.at(0) + ':' + parts.at(1);
    entry.version = parts.at(2);
    return entry;
}

bool isLwjglLibrary(const QJsonObject &library)
{
    const auto parts = library.value(QStringLiteral("name")).toString().split(':');
    return parts.size() >= 3 && isLwjglGroup(parts.at(0));
}

QVector<LwjglEntry> extractLwjgl(const QJsonArray &libraries)
{
    QVector<LwjglEntry> entries;
    for (const auto &value : libraries) {
        if (!value.isObject()) continue;
        const auto entry = entryFor(value.toObject());
        if (!entry.family.isEmpty()) entries.append(entry);
    }
    return entries;
}

// 当前生效的 LWJGL 版本：优先核心族 org.lwjgl:lwjgl / org.lwjgl.lwjgl:lwjgl，
// 没有核心族时取出现最多的版本（并列取先出现的）。
QString coreVersion(const QVector<LwjglEntry> &entries)
{
    const QStringList cores{QStringLiteral("org.lwjgl:lwjgl"),
                            QStringLiteral("org.lwjgl.lwjgl:lwjgl")};
    for (const auto &family : cores) {
        for (const auto &entry : entries) {
            if (entry.family == family) return entry.version;
        }
    }
    QHash<QString, int> counts;
    QString best;
    int bestCount = 0;
    for (const auto &entry : entries) {
        const int count = ++counts[entry.version];
        if (count > bestCount) {
            bestCount = count;
            best = entry.version;
        }
    }
    return best;
}

// 同代判定：主版本.次版本相同，且构建后缀（-mojang、-nightly-...、+legacyfabric.18）
// 完全相同。3.3.1 与 3.3.3 同代；3.3 与 3.4、3.2 与 3.3、LWJGL 2 与 LWJGL 3、
// 官方构建与社区重建都不同代。
struct Generation {
    QString base;
    QString suffix;
};

int suffixStart(const QString &text)
{
    for (int index = 0; index < text.size(); ++index) {
        const QChar ch = text.at(index);
        if (ch == '-' || ch == '+') return index;
    }
    return -1;
}

Generation generationOf(const QString &version)
{
    const QString text = version.trimmed();
    if (text.isEmpty()) return {};
    const int cut = suffixStart(text);
    const QString core = cut < 0 ? text : text.left(cut);
    const QStringList parts = core.split('.');
    if (parts.size() < 2) return {};
    auto digits = [](const QString &part) {
        if (part.isEmpty()) return false;
        for (const QChar ch : part) {
            if (!ch.isDigit()) return false;
        }
        return true;
    };
    if (!digits(parts.at(0)) || !digits(parts.at(1))) return {};
    Generation generation;
    generation.base = parts.at(0) + '.' + parts.at(1);
    generation.suffix = cut < 0 ? QString() : text.mid(cut);
    return generation;
}

bool sameGeneration(const QString &first, const QString &second)
{
    const auto a = generationOf(first);
    if (a.base.isEmpty()) return false;
    const auto b = generationOf(second);
    return a.base == b.base && a.suffix == b.suffix;
}

QVector<int> versionNumbers(const QString &version)
{
    const QString text = version.trimmed();
    const int cut = suffixStart(text);
    const QString core = cut < 0 ? text : text.left(cut);
    QVector<int> numbers;
    for (const auto &part : core.split('.')) {
        int value = 0;
        for (const QChar ch : part) {
            if (!ch.isDigit()) break;
            value = value * 10 + ch.digitValue();
        }
        numbers.append(value);
    }
    return numbers;
}

bool versionLess(const QString &first, const QString &second)
{
    const auto a = versionNumbers(first);
    const auto b = versionNumbers(second);
    const int count = qMax(a.size(), b.size());
    for (int index = 0; index < count; ++index) {
        const int left = index < a.size() ? a.at(index) : 0;
        const int right = index < b.size() ? b.at(index) : 0;
        if (left != right) return left < right;
    }
    return QString::compare(first, second, Qt::CaseSensitive) < 0;
}

// 与就绪检查/启动相同的宿主环境：当前平台、宿主原生架构、已核实的原生兼容库。
const RuntimeEnvironment &hostEnvironment()
{
    static const RuntimeEnvironment environment = RuntimeEnvironment::detected();
    return environment;
}

LibrarySelection selectForHost(const QJsonArray &libraries)
{
    const auto &environment = hostEnvironment();
    QJsonObject data;
    data.insert(QStringLiteral("libraries"), libraries);
    return selectLibraries(data, environment.capabilities.platform,
                           environment.capabilities.hostArchitecture, environment.fallbacks);
}

// 角色 = group:artifact + 基础 JAR / 原生库；不把版本号算进去，
// 这样原生兼容库（3.3.1）与候选自带的原生库（3.3.3）可以按同一角色比较。
QString roleKey(const SelectedLibrary &library)
{
    const auto parts = library.name.split(':');
    QString family = library.family;
    if (parts.size() >= 2) family = parts.at(0) + ':' + parts.at(1);
    return family + (library.native ? QStringLiteral("|native") : QStringLiteral("|base"));
}

QSet<QString> rolesOf(const LibrarySelection &selection)
{
    QSet<QString> roles;
    for (const auto &library : selection.libraries) roles.insert(roleKey(library));
    return roles;
}

QString roleDescription(const QString &role)
{
    const int bar = role.indexOf('|');
    const QString family = bar < 0 ? role : role.left(bar);
    const QString kind = bar < 0 ? QString() : role.mid(bar + 1);
    return family + (kind == QStringLiteral("native") ? i18n::text("compat.lwjgl.role.native")
                                                     : i18n::text("compat.lwjgl.role.base"));
}

// ---- 版本描述扫描与缓存 ----------------------------------------------------

struct VersionEntries {
    QString version;
    QVector<LwjglEntry> entries;
};

struct ProfileScan {
    QString directory;
    QString dirName;
    QString id; // 版本描述声明的 id（最外层）
    QVector<LwjglEntry> entries;
    QVector<VersionEntries> byVersion;
};

struct ScanSnapshot {
    QString signature;
    QVector<ProfileScan> profiles;
};

QMutex scanMutex;
QHash<QString, ScanSnapshot> scanCache;

QString versionsRootFor(const QString &gameRoot)
{
    const QString root = QDir::fromNativeSeparators(gameRoot);
    if (root.trimmed().isEmpty()) return {};
    return QDir(QDir(root).absolutePath()).filePath(QStringLiteral("versions"));
}

// 只由版本目录列表与各版本描述的（名称、大小、修改时间）组成；任何版本新增、删除、
// 改写都会改变签名并触发重新扫描。
QString scanSignature(const QString &versionsRoot)
{
    QStringList parts;
    const QDir directory(versionsRoot);
    const auto entries = directory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const auto &entry : entries) {
        const QFileInfo profile(
            QDir(entry.absoluteFilePath()).filePath(entry.fileName() + QStringLiteral(".json")));
        if (!profile.isFile()) continue;
        parts.append(entry.fileName() + ':' + QString::number(profile.size()) + ':'
                     + QString::number(profile.lastModified().toMSecsSinceEpoch()));
    }
    return parts.join('|');
}

ScanSnapshot scanProfiles(const QString &gameRoot)
{
    const QString versionsRoot = versionsRootFor(gameRoot);
    if (versionsRoot.isEmpty()) return {};
    const QString signature = scanSignature(versionsRoot);
    {
        QMutexLocker<QMutex> locker(&scanMutex);
        const auto found = scanCache.constFind(versionsRoot);
        if (found != scanCache.constEnd() && found->signature == signature) return *found;
    }
    ScanSnapshot snapshot;
    snapshot.signature = signature;
    const QDir versionsDir(versionsRoot);
    const auto directories =
        versionsDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const auto &directory : directories) {
        const QString dirName = directory.fileName();
        const QString profileDirectory = directory.absoluteFilePath();
        if (!QFileInfo(profileDirectory + '/' + dirName + QStringLiteral(".json")).isFile())
            continue;
        mcmeta::LayeredVersion layered;
        QString reason;
        if (!mcmeta::resolveVersion(profileDirectory, &layered, &reason)) continue;
        ProfileScan profile;
        profile.directory = profileDirectory;
        profile.dirName = dirName;
        profile.id = layered.data.value(QStringLiteral("id")).toString();
        if (profile.id.isEmpty()) profile.id = dirName;
        profile.entries = extractLwjgl(layered.data.value(QStringLiteral("libraries")).toArray());
        for (const auto &entry : profile.entries) {
            int index = -1;
            for (int at = 0; at < profile.byVersion.size(); ++at) {
                if (profile.byVersion.at(at).version == entry.version) {
                    index = at;
                    break;
                }
            }
            if (index < 0) {
                VersionEntries group;
                group.version = entry.version;
                profile.byVersion.append(group);
                index = profile.byVersion.size() - 1;
            }
            profile.byVersion[index].entries.append(entry);
        }
        snapshot.profiles.append(profile);
    }
    {
        QMutexLocker<QMutex> locker(&scanMutex);
        if (scanCache.size() >= 8) scanCache.clear();
        scanCache.insert(versionsRoot, snapshot);
    }
    return snapshot;
}

// ---- 文件存在性、大小与 SHA-1 缓存 -----------------------------------------

struct FileFingerprint {
    qint64 size = -1;
    qint64 modifiedMs = 0;
    QString sha1;
};

QMutex fileMutex;
QHash<QString, FileFingerprint> fileCache;

bool validSha1(const QString &value)
{
    if (value.size() != 40) return false;
    for (const QChar ch : value) {
        const QChar lower = ch.toLower();
        if (!((lower >= '0' && lower <= '9') || (lower >= 'a' && lower <= 'f'))) return false;
    }
    return true;
}

bool sha1OfFile(const QString &path, QString *sha1)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha1);
    if (!hash.addData(&file)) return false;
    const QByteArray digest = hash.result();
    if (digest.size() != 20) return false;
    *sha1 = QString::fromLatin1(digest.toHex());
    return true;
}

// 按路径缓存实际摘要；大小或修改时间变化即重新计算，文件内容替换后不会沿用旧结果。
QString cachedSha1(const QString &path, qint64 size, qint64 modifiedMs, bool *ok)
{
    *ok = true;
    {
        QMutexLocker<QMutex> locker(&fileMutex);
        const auto found = fileCache.constFind(path);
        if (found != fileCache.constEnd() && found->size == size
            && found->modifiedMs == modifiedMs && !found->sha1.isEmpty())
            return found->sha1;
    }
    QString sha1;
    if (!sha1OfFile(path, &sha1)) {
        *ok = false;
        return {};
    }
    {
        QMutexLocker<QMutex> locker(&fileMutex);
        if (fileCache.size() >= 4096) fileCache.clear();
        FileFingerprint fingerprint;
        fingerprint.size = size;
        fingerprint.modifiedMs = modifiedMs;
        fingerprint.sha1 = sha1;
        fileCache.insert(path, fingerprint);
    }
    return sha1;
}

// 只核对当前平台/架构选择出来的文件：存在、可读、声明了大小则一致、声明了摘要则一致。
bool verifySelectedFiles(const QString &root, const QVector<SelectedLibrary> &libraries,
                         QString *error)
{
    const QString librariesRoot = QDir(root).filePath(QStringLiteral("libraries"));
    for (const auto &library : libraries) {
        if (library.path.isEmpty() || !mcmeta::safeRelative(library.path)) {
            if (error) *error = i18n::text("compat.lwjgl.error.invalid_library_path").arg(library.name);
            return false;
        }
        const QString path = QDir(librariesRoot).filePath(library.path);
        const QFileInfo info(path);
        if (!info.exists() || !info.isFile()) {
            if (error) *error = i18n::text("compat.lwjgl.error.missing_library_file").arg(library.path);
            return false;
        }
        if (library.size >= 0 && info.size() != library.size) {
            if (error)
                *error = i18n::text("compat.lwjgl.error.library_size_mismatch")
                             .arg(library.path).arg(library.size).arg(info.size());
            return false;
        }
        const QString expected = library.sha1.trimmed().toLower();
        if (!expected.isEmpty()) {
            if (!validSha1(expected)) {
                if (error) *error = i18n::text("compat.lwjgl.error.invalid_checksum_declaration").arg(library.path);
                return false;
            }
            bool ok = false;
            const QString actual = cachedSha1(path, info.size(),
                                              info.lastModified().toMSecsSinceEpoch(), &ok);
            if (!ok) {
                if (error) *error = i18n::text("compat.lwjgl.error.unreadable_library").arg(library.path);
                return false;
            }
            if (actual != expected) {
                if (error) *error = i18n::text("compat.lwjgl.error.checksum_mismatch").arg(library.path);
                return false;
            }
        } else {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) {
                if (error) *error = i18n::text("compat.lwjgl.error.unreadable_library").arg(library.path);
                return false;
            }
        }
    }
    return true;
}

// ---- 目标、原生默认与候选校验 ----------------------------------------------

struct NativeLookup {
    bool resolved = false;
    bool hardError = false;
    QVector<LwjglEntry> entries;
    QString id;
    QString error;
};

// 从 gameRoot/versions 重新解析该版本的原生默认 LWJGL 子集：
//   - version 带 inheritsFrom：以继承版本（共享 profile）为原生默认；
//   - 否则按 version 的 id 找共享 profile（先目录名，再声明的 id）；
//   - 找不到磁盘描述时 resolved=false，由调用方退回当前子集。
NativeLookup resolveNative(const QString &gameRoot, const QJsonObject &version,
                           const ScanSnapshot &scan)
{
    NativeLookup result;
    QString root = QDir::fromNativeSeparators(gameRoot);
    if (root.trimmed().isEmpty()) root.clear();
    else root = QDir(root).absolutePath();
    const QString inherits = version.value(QStringLiteral("inheritsFrom")).toString();
    const bool layered = !inherits.isEmpty();
    QString wanted;
    if (layered) {
        if (!mcmeta::safeRelative(inherits) || inherits.contains('/')) {
            result.error = i18n::text("compat.lwjgl.error.invalid_inherits").arg(inherits);
            result.hardError = true;
            return result;
        }
        wanted = inherits;
    } else {
        wanted = version.value(QStringLiteral("id")).toString();
        if (wanted.isEmpty() || !mcmeta::safeRelative(wanted) || wanted.contains('/'))
            return result;
    }
    if (root.isEmpty()) {
        if (layered) {
            result.error = i18n::text("compat.lwjgl.error.no_game_dir_for_inherits").arg(wanted);
            result.hardError = true;
        }
        return result;
    }
    auto adopt = [&result](const ProfileScan &profile) {
        result.resolved = true;
        result.entries = profile.entries;
        result.id = profile.id;
    };
    if (layered) {
        // 与 mcmeta::resolveVersion 一致：继承版本必须是 versions/<id>/<id>.json。
        for (const auto &profile : scan.profiles) {
            if (profile.dirName == wanted) {
                adopt(profile);
                return result;
            }
        }
    } else {
        for (const auto &profile : scan.profiles) {
            if (profile.dirName == wanted) {
                adopt(profile);
                return result;
            }
        }
        for (const auto &profile : scan.profiles) {
            if (profile.id == wanted) {
                adopt(profile);
                return result;
            }
        }
    }
    // 扫描里没有：可能是描述存在但解析失败（版本继承缺失/循环/JSON 损坏），
    // 单独解析一次以给出具体原因。
    const QString direct = QDir(root).filePath(QStringLiteral("versions/") + wanted);
    if (QFileInfo(direct + '/' + wanted + QStringLiteral(".json")).isFile()) {
        mcmeta::LayeredVersion resolved;
        QString reason;
        if (!mcmeta::resolveVersion(direct, &resolved, &reason)) {
            result.error = i18n::text("compat.lwjgl.error.resolve_version_failed")
                               .arg(layered ? i18n::text("compat.lwjgl.word.inherited") : i18n::text("compat.lwjgl.word.original"),
                                    wanted, reason);
            result.hardError = layered;
            return result;
        }
        result.resolved = true;
        result.entries = extractLwjgl(resolved.data.value(QStringLiteral("libraries")).toArray());
        result.id = resolved.data.value(QStringLiteral("id")).toString();
        return result;
    }
    if (layered) {
        result.error = i18n::text("compat.lwjgl.error.missing_inherited_version").arg(wanted);
        result.hardError = true;
    }
    return result;
}

struct CandidateGroup {
    QString key; // 目录 + 声明的 id，用于稳定排序
    QString version;
    QVector<LwjglEntry> entries;
    QSet<QString> families;
};

struct TargetContext {
    QVector<LwjglEntry> current;
    QVector<LwjglEntry> native;
    bool nativeFromDisk = false;
    QString currentVersion;
    QString nativeVersion;
    QString referenceVersion;
    QSet<QString> originalFamilies; // group:artifact
    QSet<QString> originalRoles;    // group:artifact|base / |native
    QString error;                  // 硬错误：继承版本解析失败
};

TargetContext buildTarget(const QJsonObject &version, const QString &gameRoot,
                          const ScanSnapshot &scan)
{
    TargetContext target;
    target.current = extractLwjgl(version.value(QStringLiteral("libraries")).toArray());
    target.currentVersion = coreVersion(target.current);
    const auto lookup = resolveNative(gameRoot, version, scan);
    if (lookup.resolved) {
        target.nativeFromDisk = true;
        target.native = lookup.entries;
        target.nativeVersion = coreVersion(target.native);
    } else {
        if (lookup.hardError) target.error = lookup.error;
        target.native = target.current;
        target.nativeVersion = target.currentVersion;
    }
    target.referenceVersion = !target.nativeVersion.isEmpty() ? target.nativeVersion
                                                             : target.currentVersion;
    QJsonArray nativeLibraries;
    for (const auto &entry : target.native) nativeLibraries.append(entry.json);
    QJsonArray currentLibraries;
    for (const auto &entry : target.current) currentLibraries.append(entry.json);
    for (const auto &entry : target.native) target.originalFamilies.insert(entry.family);
    for (const auto &entry : target.current) target.originalFamilies.insert(entry.family);
    // 原组件在「当前平台 + 宿主架构」下要求的角色：基础 JAR 与原生库（含已核实的
    // 原生兼容库）。候选必须逐一覆盖，才算没有改变原组件集合。
    target.originalRoles = rolesOf(selectForHost(nativeLibraries));
    target.originalRoles.unite(rolesOf(selectForHost(currentLibraries)));
    return target;
}

QVector<CandidateGroup> candidateGroups(const ScanSnapshot &scan, const QString &reference)
{
    QVector<CandidateGroup> groups;
    for (const auto &profile : scan.profiles) {
        for (const auto &versionEntries : profile.byVersion) {
            if (!sameGeneration(versionEntries.version, reference)) continue;
            CandidateGroup group;
            group.key = profile.directory + '|' + profile.id;
            group.version = versionEntries.version;
            group.entries = versionEntries.entries;
            for (const auto &entry : versionEntries.entries) group.families.insert(entry.family);
            groups.append(group);
        }
    }
    return groups;
}

// 校验一个候选组：组件集合覆盖、当前平台架构角色齐全、本机文件存在且大小/摘要匹配。
bool validateCandidate(const CandidateGroup &group, const TargetContext &target,
                       const QString &gameRoot, QVector<QJsonObject> *subset, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    QStringList missingFamilies;
    for (const auto &family : target.originalFamilies) {
        if (!group.families.contains(family)) missingFamilies.append(family);
    }
    if (!missingFamilies.isEmpty()) {
        missingFamilies.sort();
        return fail(i18n::text("compat.lwjgl.error.candidate_missing_components")
                        .arg(group.version, missingFamilies.join(i18n::text("compat.lwjgl.list.separator_ideographic_comma"))));
    }
    QJsonArray libraries;
    QVector<QJsonObject> chosen;
    for (const auto &entry : group.entries) {
        if (!target.originalFamilies.contains(entry.family)) continue;
        libraries.append(entry.json);
        chosen.append(entry.json);
    }
    const auto selection = selectForHost(libraries);
    if (!selection.problems.isEmpty()) {
        return fail(i18n::text("compat.lwjgl.error.candidate_invalid_libraries")
                        .arg(group.version, selection.problems.join(i18n::text("compat.lwjgl.list.separator_semicolon"))));
    }
    if (!selection.missingFamilies.isEmpty()) {
        QStringList missing = selection.missingFamilies;
        missing.sort();
        const auto &environment = hostEnvironment();
        return fail(i18n::text("compat.lwjgl.error.candidate_missing_natives")
                        .arg(group.version, environment.capabilities.platform,
                             environment.capabilities.hostArchitecture,
                             missing.join(i18n::text("compat.lwjgl.list.separator_ideographic_comma"))));
    }
    const auto candidateRoles = rolesOf(selection);
    QStringList missingRoles;
    for (const auto &role : target.originalRoles) {
        if (!candidateRoles.contains(role)) missingRoles.append(role);
    }
    if (!missingRoles.isEmpty()) {
        missingRoles.sort();
        QStringList readable;
        for (const auto &role : missingRoles) readable.append(roleDescription(role));
        return fail(i18n::text("compat.lwjgl.error.candidate_missing_roles")
                        .arg(group.version, readable.join(i18n::text("compat.lwjgl.list.separator_ideographic_comma"))));
    }
    QString fileError;
    if (!verifySelectedFiles(gameRoot, selection.libraries, &fileError)) {
        return fail(i18n::text("compat.lwjgl.error.candidate_files_unusable")
                        .arg(group.version, fileError));
    }
    if (subset) *subset = chosen;
    if (error) error->clear();
    return true;
}

// 同一版本号可能由多个已安装 profile 提供（例如两份 1.21.1 描述）：优先组件集合
// 与原集合完全一致的那个，其次多出组件最少的，再按目录稳定排序；取第一个通过校验的。
bool findValidCandidate(const QVector<CandidateGroup> &groups, const QString &wanted,
                       const TargetContext &target, const QString &gameRoot,
                       QVector<QJsonObject> *subset, QString *error)
{
    QVector<CandidateGroup> matches;
    for (const auto &group : groups) {
        if (group.version == wanted) matches.append(group);
    }
    std::sort(matches.begin(), matches.end(), [&target](const CandidateGroup &a,
                                                         const CandidateGroup &b) {
        const bool aExact = a.families == target.originalFamilies;
        const bool bExact = b.families == target.originalFamilies;
        if (aExact != bExact) return aExact;
        const int aExtra = a.families.size() - target.originalFamilies.size();
        const int bExtra = b.families.size() - target.originalFamilies.size();
        if (aExtra != bExtra) return aExtra < bExtra;
        return a.key < b.key;
    });
    if (matches.isEmpty()) {
        if (error) *error = i18n::text("compat.lwjgl.error.not_installed").arg(wanted);
        return false;
    }
    QString firstError;
    for (const auto &group : matches) {
        QString reason;
        if (validateCandidate(group, target, gameRoot, subset, &reason)) {
            if (error) error->clear();
            return true;
        }
        if (firstError.isEmpty()) firstError = reason;
    }
    if (error) *error = firstError;
    return false;
}

} // namespace

QString lwjglVersion(const QJsonObject &version)
{
    return coreVersion(extractLwjgl(version.value(QStringLiteral("libraries")).toArray()));
}

QStringList lwjglChoices(const QString &gameRoot, const QJsonObject &version)
{
    const ScanSnapshot scan = scanProfiles(gameRoot);
    const TargetContext target = buildTarget(version, gameRoot, scan);
    if (!target.error.isEmpty()) return {};
    if (target.referenceVersion.isEmpty() || target.originalFamilies.isEmpty()) return {};
    if (generationOf(target.referenceVersion).base.isEmpty()) return {};
    // 排除当前生效版本：当前对象已有覆盖时按覆盖版本，否则按原生版本。
    const QString excluded = !target.currentVersion.isEmpty() ? target.currentVersion
                                                              : target.nativeVersion;
    const auto groups = candidateGroups(scan, target.referenceVersion);
    QSet<QString> versions;
    for (const auto &group : groups) {
        if (group.version != excluded) versions.insert(group.version);
    }
    QStringList sorted;
    for (const auto &candidate : versions) sorted.append(candidate);
    std::sort(sorted.begin(), sorted.end(), [](const QString &a, const QString &b) {
        return versionLess(a, b);
    });
    QStringList result;
    for (const auto &candidate : sorted) {
        QString reason;
        if (findValidCandidate(groups, candidate, target, gameRoot, nullptr, &reason))
            result.append(candidate);
    }
    return result;
}

bool applyLwjgl(QJsonObject *version, const QString &gameRoot, const QString &requested,
                QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!version) return fail(i18n::text("compat.lwjgl.error.no_version_description"));
    const ScanSnapshot scan = scanProfiles(gameRoot);
    const TargetContext target = buildTarget(*version, gameRoot, scan);
    if (!target.error.isEmpty()) return fail(target.error);
    const QString wanted = requested.trimmed();
    QVector<QJsonObject> replacement;
    if (wanted.isEmpty()) {
        // 恢复原生默认：当前没有 LWJGL 条目（例如尚未覆盖的实例层）时无需改动。
        if (target.current.isEmpty()) {
            if (error) error->clear();
            return true;
        }
        for (const auto &entry : target.native) replacement.append(entry.json);
    } else {
        if (target.referenceVersion.isEmpty() || target.originalFamilies.isEmpty())
            return fail(i18n::text("compat.lwjgl.error.no_replaceable_components"));
        const QString reference = target.referenceVersion;
        if (generationOf(wanted).base.isEmpty() || !sameGeneration(wanted, reference))
            return fail(i18n::text("compat.lwjgl.error.generation_mismatch")
                            .arg(wanted, reference));
        const auto groups = candidateGroups(scan, reference);
        bool installed = false;
        for (const auto &group : groups) {
            if (group.version == wanted) {
                installed = true;
                break;
            }
        }
        if (!installed)
            return fail(i18n::text("compat.lwjgl.error.not_installed").arg(wanted));
        QString reason;
        if (!findValidCandidate(groups, wanted, target, gameRoot, &replacement, &reason))
            return fail(reason.isEmpty() ? i18n::text("compat.lwjgl.error.verification_failed").arg(wanted)
                                         : reason);
    }
    // 原位替换：新子集放在原第一个 LWJGL 条目的位置；其余条目保持原对象与相对顺序。
    // 原对象没有 LWJGL 条目时（仅实例层覆盖场景）追加在末尾。
    const QJsonArray libraries = version->value(QStringLiteral("libraries")).toArray();
    QJsonArray updated;
    bool inserted = false;
    for (const auto &value : libraries) {
        if (value.isObject() && isLwjglLibrary(value.toObject())) {
            if (!inserted) {
                for (const auto &entry : replacement) updated.append(entry);
                inserted = true;
            }
            continue;
        }
        updated.append(value);
    }
    if (!inserted) {
        for (const auto &entry : replacement) updated.append(entry);
    }
    version->insert(QStringLiteral("libraries"), updated);
    if (error) error->clear();
    return true;
}

} // namespace components
