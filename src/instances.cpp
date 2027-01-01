#include "instances.h"

#include "i18n.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QUuid>
#include <filesystem>
#include <utility>

namespace {
// 实例元数据格式：1 只记录 javaExecutable；2 增加玩家指定的 javaChoice；
// 3 增加分组、图标、备注与启动前检查开关；4 增加组件方案 components 与
// previousComponents（唯一前态）。读取时接受 1–4（缺少的新字段用默认值或从
// 版本层元数据/模组目录补齐），写入时统一升级到 4，旧文件不会因缺少新字段而丢失。
constexpr int schemaVersion = 4;
constexpr int minimumSchemaVersion = 1;
constexpr int maxNameLength = 48;
constexpr int maxSlugLength = 40;
constexpr int maxGroupLength = 64;
constexpr int maxIconLength = 512;
constexpr int maxNotesLength = 10000;

QString defaultFilePath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/instances.json");
}

bool validRoot(const QString &path)
{
    return QDir::isAbsolutePath(path) && !path.startsWith(':') && !path.contains(QChar::Null)
           && !QDir(path).isRoot() && path == QDir::cleanPath(path);
}

void assignError(QString *error, const QString &text)
{
    if (error) *error = text;
}

// 实例 id 同时用作目录名：只接受可安全拼接的安全字符，且拒绝 . 与 ..。
bool validId(const QString &id)
{
    if (id.isEmpty() || id.size() > 96) return false;
    if (id.contains('/') || id.contains('\\') || id.contains(QStringLiteral(".."))) return false;
    if (id.startsWith('.') || id.endsWith('.')) return false;
    for (const auto character : id) {
        if (character.isLetterOrNumber() && character.unicode() < 128) continue;
        if (character == '.' || character == '-' || character == '_') continue;
        return false;
    }
    return true;
}

// 文件名安全的标识片段：非 ASCII 字符（例如中文实例名）不进入目录名。
QString slug(const QString &value)
{
    QString result;
    for (const auto character : value) {
        const bool asciiWord = character.isLetterOrNumber() && character.unicode() < 128;
        if (asciiWord || character == '-' || character == '_') {
            result += character.toLower();
        } else if (!result.isEmpty() && !result.endsWith('-')) {
            result += '-';
        }
    }
    while (result.endsWith('-')) result.chop(1);
    if (result.size() > maxSlugLength) {
        result.truncate(maxSlugLength);
        while (result.endsWith('-')) result.chop(1);
    }
    return result.isEmpty() ? QStringLiteral("instance") : result;
}

bool overlaps(const QString &a, const QString &b)
{
    return a == b || a.startsWith(b + '/') || b.startsWith(a + '/');
}

bool safeDirectory(QString path)
{
    while (!QDir(path).isRoot()) {
        const QFileInfo info(path);
        if (info.isSymLink() || info.isJunction() || (info.exists() && !info.isDir())) return false;
        path = info.absolutePath();
    }
    return true;
}

bool verifiedCopy(const QString &source, const QString &dest)
{
    if (!QFile::copy(source, dest)) return false;
    QFile from(source), to(dest);
    if (!from.open(QIODevice::ReadOnly) || !to.open(QIODevice::ReadOnly)) return false;
    while (!from.atEnd()) {
        const auto bytes = from.read(256 * 1024);
        if (bytes.isEmpty() || bytes != to.read(bytes.size())) return false;
    }
    return to.atEnd() && from.error() == QFile::NoError && to.error() == QFile::NoError;
}

// 只重建启动器为旧版游戏创建的重定向。目录遍历不跟随链接，其他链接交给玩家处理。
QString migratedLink(const QFileInfo &entry, const QString &source, const QString &game,
                     const QString &target)
{
    const QString relative = entry.filePath().mid(source.size() + 1);
    const auto original = entry.symLinkTarget();
    const bool instances = QFileInfo(source).fileName() == "instances";
    if (instances) {
        const auto id = relative.section('/', 0, 0);
        if (!validId(id)) return {};
        const auto inside = relative.mid(id.size());
        if ((inside == "/.launcher/legacy-home/.minecraft"
             || inside == "/.launcher/legacy-home/Library/Application Support/minecraft")
            && original == source + '/' + id)
            return target + "/instances/" + id;
        if (!inside.startsWith("/resources/")) return {};
    } else if (source != game + "/assets" || !relative.startsWith("virtual/")) {
        return {};
    }
    if (!original.startsWith(game + "/assets/objects/") || !QFileInfo(original).isFile()
        || QFileInfo(original).canonicalFilePath() != original) return {};
    return target + original.mid(game.size());
}

// 两遍遍历：先检查目录边界和容量，再写入独占临时目录。枚举失败不能当成空目录。
bool transferTree(const QString &source, const QString &dest, qint64 &available,
                  const QString &game, const QString &target)
{
    namespace fs = std::filesystem;
    if (!dest.isEmpty() && !QDir().mkdir(dest)) return false;
    const QFileInfo base(source);
    if (base.isSymLink() || base.isJunction()) return false;
    if (!base.exists()) return true;
    std::error_code ec;
    fs::recursive_directory_iterator it(base.filesystemFilePath(), ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const QFileInfo entry(it->path());
        const auto output = dest + entry.filePath().mid(source.size());
        if (entry.isJunction()) return false;
        if (entry.isSymLink()) {
            const auto remapped = migratedLink(entry, source, game, target);
            if (remapped.isEmpty() || (!dest.isEmpty() && !QFile::link(remapped, output))) return false;
            continue;
        }
        if (entry.isDir()) {
            if (!dest.isEmpty() && !QDir().mkdir(output)) return false;
        } else if (entry.isFile()) {
            if (dest.isEmpty()) {
                const auto size = entry.size();
                if (size < 0 || size > available) return false;
                available -= size;
            } else if (!verifiedCopy(entry.filePath(), output)) {
                return false;
            }
        } else {
            return false;
        }
    }
    return !ec;
}

bool printable(const QString &value)
{
    for (const auto character : value) {
        if (!character.isPrint()) return false;
    }
    return true;
}

bool multilinePrintable(const QString &value)
{
    for (const auto character : value) {
        if (!character.isPrint() && character != '\n' && character != '\r' && character != '\t')
            return false;
    }
    return true;
}

bool validIcon(const QString &value)
{
    if (value.size() > maxIconLength) return false;
    if (value.size() == 0) return true;
    if (!printable(value)) return false;
    // 图标既可以是主题图标名（字母、数字、-、_），也可以是绝对图片路径（/… 或 file:…）。
    if (value.startsWith('/') || value.startsWith(QStringLiteral("file:"))
        || (value.size() > 2 && value.at(1) == ':'
            && (value.at(2) == '/' || value.at(2) == '\\')))
        return true;
    for (const auto character : value) {
        if (character.isLetterOrNumber() && character.unicode() < 128) continue;
        if (character == '-' || character == '_') continue;
        return false;
    }
    return true;
}
// 读取旧索引时宽容处理：超长截断、非法值退回默认，不让手改坏一个字段就丢掉整个实例。
QString sanitizedGroup(const QString &value)
{
    auto text = value.trimmed();
    if (text.size() > maxGroupLength) text.truncate(maxGroupLength);
    return printable(text) ? text : QString();
}

QString sanitizedIcon(const QString &value)
{
    const auto text = value.trimmed();
    return validIcon(text) ? text : QString();
}

QString sanitizedNotes(const QString &value)
{
    QString text = value;
    if (text.size() > maxNotesLength) text.truncate(maxNotesLength);
    return multilinePrintable(text) ? text : QString();
}
} // namespace

namespace {
// ---- 组件方案：字段校验、旧实例补齐与受管 OptiFine 模组文件的事务处理 ----

constexpr int maxComponentTokenLength = 96;
constexpr int maxComponentFileNameLength = 255;
constexpr int maxComponentPatches = 512;

bool lowercaseSha256(const QString &value)
{
    if (value.size() != 64) return false;
    for (const auto character : value) {
        const auto code = character.unicode();
        const bool digit = code >= 0x30 && code <= 0x39;
        const bool lower = code >= 0x61 && code <= 0x66;
        if (!digit && !lower) return false;
    }
    return true;
}

// 版本号、构建标识等单段令牌：ASCII 字母数字开头，只含字母数字与 . _ + -。
bool safeComponentToken(const QString &value)
{
    if (value.size() == 0 || value.size() > maxComponentTokenLength || !printable(value))
        return false;
    if (value.contains(QStringLiteral(".."))) return false;
    const auto first = value.at(0);
    if (!(first.isLetterOrNumber() && first.unicode() < 128)) return false;
    for (const auto character : value) {
        if (character.isLetterOrNumber() && character.unicode() < 128) continue;
        if (character == QLatin1Char('.') || character == QLatin1Char('_')
            || character == QLatin1Char('+') || character == QLatin1Char('-'))
            continue;
        return false;
    }
    return true;
}

// mods/ 下的纯文件名：不含路径分隔符、控制字符与 ..，不会借目录穿越写到别处。
bool safeComponentFileName(const QString &value)
{
    if (value.size() == 0 || value.size() > maxComponentFileNameLength || !printable(value))
        return false;
    if (value == QStringLiteral(".") || value == QStringLiteral("..")) return false;
    if (value.contains(QStringLiteral("..")) || value.contains(QLatin1Char('/'))
        || value.contains(QLatin1Char('\\')))
        return false;
    return true;
}

QString hashOfFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

// 组件 JAR 的固定缓存位置：<instanceDir>/.launcher/components/blobs/<hash>.jar。
QString blobPathFor(const QString &instanceDirectory, const QString &hash)
{
    return instanceDirectory + QLatin1Char('/') + components::blobRelativePath(hash);
}

// 只有缓存文件存在且内容哈希与名称一致时，这个哈希才算受本实例信任。
bool trustedBlob(const QString &instanceDirectory, const QString &hash)
{
    if (!lowercaseSha256(hash)) return false;
    const auto path = blobPathFor(instanceDirectory, hash);
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink()) return false;
    return hashOfFile(path) == hash;
}

QString loaderKeyForName(const QString &loaderName)
{
    if (loaderName == QStringLiteral("Fabric Loader")) return QStringLiteral("fabric");
    if (loaderName == QStringLiteral("Quilt Loader")) return QStringLiteral("quilt");
    if (loaderName == QStringLiteral("Forge")) return QStringLiteral("forge");
    if (loaderName == QStringLiteral("NeoForge")) return QStringLiteral("neoforge");
    if (loaderName == QStringLiteral("Legacy Fabric")) return QStringLiteral("legacyfabric");
    if (loaderName == QStringLiteral("LiteLoader")) return QStringLiteral("liteloader");
    return {};
}

// 独立 OptiFine 的版本目录名形如 1.20.1-OptiFine_HD_U_I6。
QString optiFineBuildFromId(const QString &id)
{
    const QString marker = QStringLiteral("-OptiFine_");
    const auto pos = id.indexOf(marker);
    if (pos < 0) return {};
    const auto build = id.mid(pos + marker.size());
    return safeComponentToken(build) ? build : QString();
}

QString optiFineBuildFromLayered(const mcmeta::LayeredVersion &layered, const QString &gameVersion)
{
    for (const auto &id : layered.chain) {
        const auto build = optiFineBuildFromId(id);
        if (!build.isEmpty()) return build;
    }
    const auto game = gameVersion.isEmpty() ? layered.baseId : gameVersion;
    const QString prefix = QStringLiteral("optifine:OptiFine:");
    for (const auto &entry : layered.data.value(QStringLiteral("libraries")).toArray()) {
        const auto name = entry.toObject().value(QStringLiteral("name")).toString();
        if (!name.startsWith(prefix)) continue;
        auto version = name.mid(prefix.size());
        if (!game.isEmpty() && version.startsWith(game + QLatin1Char('_')))
            version = version.mid(game.size() + 1);
        else {
            const auto underscore = version.indexOf(QLatin1Char('_'));
            if (underscore < 0) continue;
            version = version.mid(underscore + 1);
        }
        if (safeComponentToken(version)) return version;
    }
    return {};
}

// 组合安装的 OffiFine 模组文件名：OptiFine-<游戏版本>_<构建>.jar（旧安装包可能是
// OptiFine_<游戏版本>_<构建>.jar）。只从文件名与内容识别，不修改文件。
QString optiFineBuildFromModName(const QString &fileName, const QString &gameVersion)
{
    if (!fileName.startsWith(QStringLiteral("OptiFine"), Qt::CaseInsensitive)) return {};
    auto rest = fileName.mid(9);
    if (rest.startsWith(QLatin1Char('-')) || rest.startsWith(QLatin1Char('_')))
        rest = rest.mid(1);
    if (!rest.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive)) return {};
    rest.chop(4);
    if (!gameVersion.isEmpty() && rest.startsWith(gameVersion + QLatin1Char('_')))
        rest = rest.mid(gameVersion.size() + 1);
    else {
        const auto underscore = rest.indexOf(QLatin1Char('_'));
        if (underscore < 0) return {};
        rest = rest.mid(underscore + 1);
    }
    return safeComponentToken(rest) ? rest : QString();
}

struct DetectedMod {
    QString name;
    QString hash;
    QString build;
    bool enabled = true;
};

// 旧实例的组合 OptiFine 模组只读识别：mods/ 中恰好有一个可识别的 OptiFine 模组
// 时才认为它是当前方案的一部分；不删除、不改名，存在多个时保持无法判断。
QList<DetectedMod> detectedOptiFineMods(const GameInstance &instance)
{
    QList<DetectedMod> found;
    const QFileInfo mods(instance.modsDirectory());
    if (!mods.isDir() || mods.isSymLink()) return found;
    const auto entries = QDir(instance.modsDirectory())
                             .entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const auto &entry : entries) {
        if (entry.isSymLink()) continue;
        auto fileName = entry.fileName();
        bool enabled = true;
        if (fileName.endsWith(QStringLiteral(".disabled"), Qt::CaseInsensitive)) {
            enabled = false;
            fileName.chop(9);
        }
        const auto build = optiFineBuildFromModName(fileName, instance.gameVersion);
        if (build.isEmpty()) continue;
        const auto hash = hashOfFile(entry.filePath());
        if (hash.isEmpty()) continue;
        found.append({fileName, hash, build, enabled});
    }
    return found;
}

// 读取索引时的宽容归一：非法字段退回默认；不在这里访问磁盘。
components::Plan sanitizedPlan(components::Plan plan)
{
    if (plan.loader.isEmpty() || !components::validLoaderKey(plan.loader))
        plan.loader = QStringLiteral("none");
    if (!plan.loaderVersion.isEmpty() && !safeComponentToken(plan.loaderVersion))
        plan.loaderVersion.clear();
    if (!plan.optiFine.isEmpty() && !safeComponentToken(plan.optiFine)) plan.optiFine.clear();
    if (!plan.lwjgl.isEmpty() && !safeComponentToken(plan.lwjgl)) plan.lwjgl.clear();
    if (!plan.disabledLoader.isEmpty()
        && (plan.disabledLoader == QStringLiteral("none")
            || !components::validLoaderKey(plan.disabledLoader)))
        plan.disabledLoader.clear();
    if (!plan.disabledLoaderVersion.isEmpty() && !safeComponentToken(plan.disabledLoaderVersion))
        plan.disabledLoaderVersion.clear();
    if (!plan.disabledOptiFine.isEmpty() && !safeComponentToken(plan.disabledOptiFine))
        plan.disabledOptiFine.clear();
    if (plan.replacement.isEmpty() || !lowercaseSha256(plan.replacement)
        || !safeComponentFileName(plan.replacementName)) {
        plan.replacement.clear();
        plan.replacementName.clear();
        plan.replacementEnabled = true;
    }
    if (plan.optiFineMod.isEmpty() || plan.optiFineHash.isEmpty()
        || !safeComponentFileName(plan.optiFineMod) || !lowercaseSha256(plan.optiFineHash)
        || (plan.optiFine.isEmpty() && plan.disabledOptiFine.isEmpty())) {
        plan.optiFineMod.clear();
        plan.optiFineHash.clear();
    }
    // 启用优先于禁用；加载器禁用时版本归到 disabledLoaderVersion。
    if (plan.loader != QStringLiteral("none")) {
        plan.disabledLoader.clear();
        plan.disabledLoaderVersion.clear();
    } else {
        if (!plan.loaderVersion.isEmpty()) {
            if (!plan.disabledLoader.isEmpty() && plan.disabledLoaderVersion.isEmpty())
                plan.disabledLoaderVersion = plan.loaderVersion;
            plan.loaderVersion.clear();
        }
        if (plan.disabledLoader.isEmpty()) plan.disabledLoaderVersion.clear();
    }
    if (!plan.optiFine.isEmpty()) plan.disabledOptiFine.clear();
    QList<components::Patch> patches;
    for (const auto &patch : plan.patches) {
        if (!lowercaseSha256(patch.hash) || !safeComponentFileName(patch.name)) continue;
        patches.append(patch);
    }
    plan.patches = patches;
    return plan;
}

// 严格校验并归一化一份组件方案。要求：版本目录位于实例共享的游戏根目录内、
// 可读取（或调用方允许仅有目录名）、Java 存在、字段与状态一致、哈希与文件名安全。
// 成功时 *normalized 是写入索引的完整方案（本机路径与传入值一致）。
bool validatePlan(const components::Plan &input, const QString &gameRoot,
                  bool requireResolvedVersion, components::Plan *normalized, QString *error)
{
    const auto fail = [error](const QString &text) {
        assignError(error, text);
        return false;
    };
    components::Plan plan = input;
    if (plan.versionDirectory.isEmpty()) return fail(i18n::text("instance.store.error.missing_version_directory"));
    if (!validRoot(plan.versionDirectory) || !printable(plan.versionDirectory))
        return fail(i18n::text("instance.store.error.version_directory_not_normalized"));
    if (!QFileInfo(plan.versionDirectory).isDir())
        return fail(i18n::text("instance.store.error.version_directory_not_found").arg(plan.versionDirectory));
    if (!validRoot(gameRoot) || !QFileInfo(gameRoot).isDir())
        return fail(i18n::text("instance.store.error.game_root_unavailable").arg(gameRoot));
    if (mcmeta::gameRootFor(plan.versionDirectory) != gameRoot
        || !plan.versionDirectory.startsWith(gameRoot + QStringLiteral("/versions/")))
        return fail(i18n::text("instance.store.error.version_outside_game_root")
                        .arg(plan.versionDirectory));
    if (plan.javaExecutable.isEmpty()) return fail(i18n::text("instance.store.error.missing_java_runtime"));
    if (!QDir::isAbsolutePath(plan.javaExecutable)
        || plan.javaExecutable != QDir::cleanPath(plan.javaExecutable)
        || !printable(plan.javaExecutable))
        return fail(i18n::text("instance.store.error.java_not_normalized"));
    if (!QFileInfo(plan.javaExecutable).isFile())
        return fail(i18n::text("instance.store.error.java_not_found").arg(plan.javaExecutable));

    mcmeta::LayeredVersion layered;
    QString layeredError;
    const bool resolved = mcmeta::resolveVersion(plan.versionDirectory, &layered, &layeredError);
    if (!resolved && requireResolvedVersion)
        return fail(i18n::text("instance.store.error.version_unreadable")
                        .arg(plan.versionDirectory, layeredError));
    if (resolved) {
        if (plan.minecraft.isEmpty()) plan.minecraft = layered.baseId;
        else if (plan.minecraft != layered.baseId)
            return fail(i18n::text("instance.store.error.version_mismatch")
                            .arg(layered.baseId, plan.minecraft));
    } else {
        const auto directoryName = QFileInfo(plan.versionDirectory).fileName();
        if (plan.minecraft.isEmpty()) plan.minecraft = directoryName;
        else if (plan.minecraft != directoryName)
            return fail(i18n::text("instance.store.error.version_unverifiable")
                            .arg(plan.versionDirectory, plan.minecraft));
    }
    if (!safeComponentToken(plan.minecraft))
        return fail(i18n::text("instance.store.error.invalid_minecraft_version").arg(plan.minecraft));

    if (plan.loader.isEmpty()) plan.loader = QStringLiteral("none");
    if (!components::validLoaderKey(plan.loader))
        return fail(i18n::text("instance.store.error.unknown_loader").arg(plan.loader));
    if (!plan.loaderVersion.isEmpty() && !safeComponentToken(plan.loaderVersion))
        return fail(i18n::text("instance.store.error.invalid_loader_version").arg(plan.loaderVersion));
    if (!plan.optiFine.isEmpty() && !safeComponentToken(plan.optiFine))
        return fail(i18n::text("instance.store.error.invalid_optifine_build").arg(plan.optiFine));
    if (!plan.lwjgl.isEmpty() && !safeComponentToken(plan.lwjgl))
        return fail(i18n::text("instance.store.error.invalid_lwjgl_version").arg(plan.lwjgl));
    if (!plan.disabledLoader.isEmpty()
        && (plan.disabledLoader == QStringLiteral("none")
            || !components::validLoaderKey(plan.disabledLoader)))
        return fail(i18n::text("instance.store.error.invalid_disabled_loader").arg(plan.disabledLoader));
    if (!plan.disabledLoaderVersion.isEmpty() && !safeComponentToken(plan.disabledLoaderVersion))
        return fail(i18n::text("instance.store.error.invalid_disabled_loader_version").arg(plan.disabledLoaderVersion));
    if (!plan.disabledOptiFine.isEmpty() && !safeComponentToken(plan.disabledOptiFine))
        return fail(i18n::text("instance.store.error.invalid_disabled_optifine").arg(plan.disabledOptiFine));
    if (plan.loader != QStringLiteral("none")) {
        if (!plan.disabledLoader.isEmpty() || !plan.disabledLoaderVersion.isEmpty())
            return fail(i18n::text("instance.store.error.loader_and_disabled_loader"));
    } else {
        if (!plan.loaderVersion.isEmpty())
            return fail(i18n::text("instance.store.error.loader_version_without_loader"));
        if (plan.disabledLoader.isEmpty() && !plan.disabledLoaderVersion.isEmpty())
            return fail(i18n::text("instance.store.error.disabled_loader_version_without_loader"));
    }
    if (!plan.optiFine.isEmpty() && !plan.disabledOptiFine.isEmpty())
        return fail(i18n::text("instance.store.error.optifine_and_disabled_optifine"));

    const bool hasMod = !plan.optiFineMod.isEmpty() || !plan.optiFineHash.isEmpty();
    if (hasMod) {
        if (!safeComponentFileName(plan.optiFineMod))
            return fail(i18n::text("instance.store.error.invalid_managed_mod_name"));
        if (!lowercaseSha256(plan.optiFineHash))
            return fail(i18n::text("instance.store.error.invalid_managed_mod_hash"));
        if (plan.optiFine.isEmpty() && plan.disabledOptiFine.isEmpty())
            return fail(i18n::text("instance.store.error.managed_mod_without_optifine"));
    }

    if (resolved) {
        const auto detectedLoader = loaderKeyForName(layered.loaderName);
        if (!detectedLoader.isEmpty() && detectedLoader != plan.loader)
            return fail(i18n::text("instance.store.error.detected_loader_mismatch")
                            .arg(detectedLoader, plan.loader));
        const auto standalone = optiFineBuildFromLayered(layered, plan.minecraft);
        if (!standalone.isEmpty()) {
            if (plan.optiFine != standalone)
                return fail(i18n::text("instance.store.error.standalone_optifine_mismatch")
                                .arg(standalone, plan.optiFine));
            if (hasMod)
                return fail(i18n::text("instance.store.error.standalone_optifine_with_combo_mod"));
            if (plan.loader != QStringLiteral("none"))
                return fail(i18n::text("instance.store.error.standalone_optifine_with_loader"));
        } else if (!plan.optiFine.isEmpty() && !hasMod) {
            return fail(i18n::text("instance.store.error.optifine_requires_standalone_or_mod"));
        }
    }

    if (plan.patches.size() > maxComponentPatches)
        return fail(i18n::text("instance.store.error.too_many_patches").arg(maxComponentPatches));
    QSet<QString> seenPatches;
    for (const auto &patch : plan.patches) {
        if (!lowercaseSha256(patch.hash))
            return fail(i18n::text("instance.store.error.invalid_patch_hash").arg(patch.name));
        if (!safeComponentFileName(patch.name))
            return fail(i18n::text("instance.store.error.invalid_patch_name").arg(patch.name));
        if (seenPatches.contains(patch.hash))
            return fail(i18n::text("instance.store.error.duplicate_patch_hash").arg(patch.name));
        seenPatches.insert(patch.hash);
    }
    if (plan.replacement.isEmpty()) {
        if (!plan.replacementName.isEmpty())
            return fail(i18n::text("instance.store.error.replacement_missing_hash"));
        plan.replacementEnabled = true;
    } else {
        if (!lowercaseSha256(plan.replacement))
            return fail(i18n::text("instance.store.error.invalid_replacement_hash"));
        if (!safeComponentFileName(plan.replacementName))
            return fail(i18n::text("instance.store.error.invalid_replacement_name"));
    }
    if (normalized) *normalized = plan;
    if (error) error->clear();
    return true;
}

// 受管模组文件事务：先把将被替换/移除的旧文件改名进实例内的临时备份目录，再写入
// 目标内容；索引写入失败或中途出错时 abort() 删掉新写入的文件并把旧文件放回原处。
struct ModFileUndo {
    QString backupDirectory;
    QStringList placedPaths;
    QList<QPair<QString, QString>> backups;
    bool active = false;

    void abort()
    {
        if (!active) return;
        for (const auto &path : std::as_const(placedPaths)) QFile::remove(path);
        for (const auto &pair : std::as_const(backups)) {
            QFile::remove(pair.first);
            if (!QFile::rename(pair.second, pair.first)) QFile::copy(pair.second, pair.first);
        }
        if (!backupDirectory.isEmpty()) QDir(backupDirectory).removeRecursively();
        active = false;
    }

    void commit()
    {
        if (!active) return;
        if (!backupDirectory.isEmpty()) QDir(backupDirectory).removeRecursively();
        active = false;
    }
};

bool enabledCombo(const components::Plan &plan)
{
    return !plan.optiFine.isEmpty() && !plan.optiFineMod.isEmpty() && !plan.optiFineHash.isEmpty();
}

bool sameOptiFineFiles(const components::Plan &before, const components::Plan &after)
{
    return before.optiFineMod == after.optiFineMod && before.optiFineHash == after.optiFineHash
           && enabledCombo(before) == enabledCombo(after);
}

// 让 mods/ 中的受管 OptiFine 模组与方案一致：
//  - 启用的组合：mods/<optiFineMod> 内容为 optiFineHash，禁用副本移除；
//  - 禁用的组合（optiFine 为空但保留 disabledOptiFine 与模组记录）：
//    mods/<optiFineMod>.disabled 内容为 optiFineHash，启用副本移除；
//  - 方案不再带模组记录：移除旧记录对应的受管文件或禁用副本。
// 只有内容哈希与 before/after 记录匹配且能在本实例缓存或备份中核对的旧文件才会被
// 覆盖或删除；旧实例里未经缓存管理的 OptiFine 模组保持原样（启用中的冲突会拒绝
// 本次变更，禁用副本不影响启动则保留）。
bool prepareModChange(const GameInstance &instance, const components::Plan &before,
                      const components::Plan &after, ModFileUndo *undo, QString *error)
{
    const auto fail = [error](const QString &text) {
        assignError(error, text);
        return false;
    };
    if (sameOptiFineFiles(before, after)) return true;
    const auto instanceDir = instance.directory;
    const QFileInfo instanceInfo(instanceDir);
    if (!instanceInfo.isDir() || instanceInfo.isSymLink())
        return fail(i18n::text("instance.store.error.instance_directory_unavailable"));
    const auto modsDir = instance.modsDirectory();
    const QFileInfo modsInfo(modsDir);
    if (modsInfo.isSymLink() || (modsInfo.exists() && !modsInfo.isDir()))
        return fail(i18n::text("instance.store.error.mods_directory_unavailable"));
    for (const auto &name : {QStringLiteral(".launcher"), QStringLiteral(".launcher/components")}) {
        const QFileInfo info(instanceDir + QLatin1Char('/') + name);
        if (info.isSymLink() || (info.exists() && !info.isDir()))
            return fail(i18n::text("instance.store.error.components_directory_unavailable"));
    }

    QStringList names;
    for (const auto &name : {before.optiFineMod, after.optiFineMod}) {
        if (!name.isEmpty() && !names.contains(name)) names.append(name);
    }
    struct Entry {
        QString name;
        bool disabled = false;
        QString path;
        bool exists = false;
        bool regular = false;
        QString hash;
    };
    QList<Entry> entries;
    for (const auto &name : std::as_const(names)) {
        for (const bool disabled : {false, true}) {
            Entry entry;
            entry.name = name;
            entry.disabled = disabled;
            entry.path = modsDir + QLatin1Char('/') + name
                          + (disabled ? QStringLiteral(".disabled") : QString());
            const QFileInfo info(entry.path);
            entry.exists = info.exists() || info.isSymLink();
            entry.regular = entry.exists && info.isFile() && !info.isSymLink();
            if (entry.regular) entry.hash = hashOfFile(entry.path);
            entries.append(entry);
        }
    }

    QMap<QString, QString> desired;
    if (!after.optiFineMod.isEmpty()) {
        const auto path = modsDir + QLatin1Char('/') + after.optiFineMod
                          + (enabledCombo(after) ? QString() : QStringLiteral(".disabled"));
        desired.insert(path, after.optiFineHash);
    }
    const auto recorded = [&before, &after](const QString &hash) {
        return !hash.isEmpty()
               && (hash == before.optiFineHash || hash == after.optiFineHash);
    };
    const auto removable = [&instanceDir, &recorded](const QString &hash) {
        return recorded(hash) && trustedBlob(instanceDir, hash);
    };

    QStringList movePaths;
    QMap<QString, QString> moveHashes;
    QMap<QString, QString> writes;

    // 目标路径：已有相同内容就保留；已有其他内容时只允许替换可核对的受管对象。
    for (auto it = desired.cbegin(); it != desired.cend(); ++it) {
        const auto &path = it.key();
        const auto &hash = it.value();
        const QFileInfo info(path);
        const bool exists = info.exists() || info.isSymLink();
        if (!exists) {
            writes.insert(path, hash);
            continue;
        }
        if (!info.isFile() || info.isSymLink())
            return fail(i18n::text("instance.store.error.mod_path_not_regular")
                            .arg(QFileInfo(path).fileName()));
        const auto current = hashOfFile(path);
        if (current == hash) continue;
        if (current.isEmpty() || !removable(current))
            return fail(i18n::text("instance.store.error.mod_name_conflict")
                            .arg(QFileInfo(path).fileName()));
        movePaths.append(path);
        moveHashes.insert(path, current);
        writes.insert(path, hash);
    }

    // 不在目标状态里的旧文件：可核对的受管文件或内容正好被需要的文件才移除；
    // 旧实例的禁用副本保持只读原样。
    for (const auto &entry : std::as_const(entries)) {
        if (desired.contains(entry.path) || !entry.exists) continue;
        if (!entry.regular) {
            if (entry.disabled) continue;
            return fail(i18n::text("instance.store.error.mod_not_regular")
                            .arg(QFileInfo(entry.path).fileName()));
        }
        const bool wantedElsewhere = desired.values().contains(entry.hash);
        if (wantedElsewhere || removable(entry.hash)) {
            if (!movePaths.contains(entry.path)) {
                movePaths.append(entry.path);
                moveHashes.insert(entry.path, entry.hash);
            }
            continue;
        }
        if (entry.disabled) continue;
        return fail(i18n::text("instance.store.error.mod_not_managed")
                        .arg(QFileInfo(entry.path).fileName()));
    }

    // 预先确认每个待写入内容都有可信来源（本实例缓存或刚备份的旧文件），再动文件。
    QMap<QString, QString> sources;
    for (auto it = writes.cbegin(); it != writes.cend(); ++it) {
        const auto &hash = it.value();
        if (trustedBlob(instanceDir, hash)) {
            sources.insert(it.key(), blobPathFor(instanceDir, hash));
            continue;
        }
        for (auto backup = moveHashes.cbegin(); backup != moveHashes.cend(); ++backup) {
            if (backup.value() == hash) {
                sources.insert(it.key(), QStringLiteral("backup:") + backup.key());
                break;
            }
        }
        if (!sources.contains(it.key()))
            return fail(i18n::text("instance.store.error.missing_verified_component_cache")
                            .arg(hash, QFileInfo(it.key()).fileName()));
    }

    if (movePaths.isEmpty() && writes.isEmpty()) return true;
    if (!QDir().mkpath(modsDir)) return fail(i18n::text("instance.store.error.create_mods_directory").arg(modsDir));
    const auto componentsDir = instanceDir + QStringLiteral("/.launcher/components");
    if (!QDir().mkpath(componentsDir))
        return fail(i18n::text("instance.store.error.create_components_directory").arg(componentsDir));
    const auto backupDirectory = componentsDir + QStringLiteral("/.mods-undo-")
                                  + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!QDir().mkpath(backupDirectory))
        return fail(i18n::text("instance.store.error.create_mod_backup_directory").arg(backupDirectory));
    undo->backupDirectory = backupDirectory;
    undo->active = true;
    for (int index = 0; index < movePaths.size(); ++index) {
        const auto &path = movePaths.at(index);
        const auto backup = backupDirectory + QStringLiteral("/backup-")
                            + QString::number(index) + QLatin1Char('-')
                            + QFileInfo(path).fileName();
        if (!QFile::rename(path, backup)) {
            undo->abort();
            return fail(i18n::text("instance.store.error.stage_mod_file").arg(path));
        }
        undo->backups.append(qMakePair(path, backup));
    }
    for (auto it = writes.cbegin(); it != writes.cend(); ++it) {
        const auto &path = it.key();
        const auto &hash = it.value();
        auto source = sources.value(path);
        if (source.startsWith(QStringLiteral("backup:"))) {
            const auto original = source.mid(7);
            source.clear();
            for (const auto &pair : std::as_const(undo->backups)) {
                if (pair.first == original) {
                    source = pair.second;
                    break;
                }
            }
        }
        if (source.isEmpty() || !QFile::copy(source, path)) {
            undo->abort();
            return fail(i18n::text("instance.store.error.write_mod_file").arg(path));
        }
        undo->placedPaths.append(path);
        if (hashOfFile(path) != hash) {
            undo->abort();
            return fail(i18n::text("instance.store.error.verify_written_mod_file").arg(path));
        }
    }
    return true;
}
} // namespace

components::Plan components::current(const GameInstance &instance)
{
    components::Plan plan = instance.components;
    // 旧索引没有组件数据时，三个本机字段都为空；有任意一个就视为已保存的方案。
    const bool stored = !plan.versionDirectory.isEmpty() || !plan.javaExecutable.isEmpty()
                        || !plan.minecraft.isEmpty();
    plan.versionDirectory = instance.versionDirectory;
    plan.javaExecutable = instance.javaExecutable;
    if (!instance.gameVersion.isEmpty()) plan.minecraft = instance.gameVersion;
    if (!stored) {
        plan.loader.clear();
        plan.loaderVersion.clear();
        plan.optiFine.clear();
        plan.lwjgl.clear();
        plan.patches.clear();
        plan.replacement.clear();
        plan.replacementName.clear();
        plan.replacementEnabled = true;
        plan.disabledLoader.clear();
        plan.disabledLoaderVersion.clear();
        plan.disabledOptiFine.clear();
        plan.optiFineMod.clear();
        plan.optiFineHash.clear();
        mcmeta::LayeredVersion layered;
        if (mcmeta::resolveVersion(instance.versionDirectory, &layered)) {
            const auto key = loaderKeyForName(layered.loaderName);
            plan.loader = key.isEmpty() ? QStringLiteral("none") : key;
            if (!key.isEmpty()) plan.loaderVersion = layered.loaderVersion;
            const auto build = optiFineBuildFromLayered(layered, instance.gameVersion);
            if (!build.isEmpty()) plan.optiFine = build;
        } else {
            plan.loader = QStringLiteral("none");
        }
        // 独立 OptiFine 从层元数据识别；组合安装的 OptiFine 模组保守只读识别。
        if (plan.optiFine.isEmpty()) {
            const auto mods = detectedOptiFineMods(instance);
            if (mods.size() == 1) {
                const auto &mod = mods.first();
                plan.optiFineMod = mod.name;
                plan.optiFineHash = mod.hash;
                if (mod.enabled) plan.optiFine = mod.build;
                else plan.disabledOptiFine = mod.build;
            }
        }
    }
    if (plan.loader.isEmpty()) plan.loader = QStringLiteral("none");
    return plan;
}
InstanceStore::InstanceStore(QString filePath, QString instancesRoot)
    : path(filePath.isEmpty() ? defaultFilePath() : std::move(filePath)),
      explicitRoot(std::move(instancesRoot)),
      managed(QFileInfo(path).absolutePath() + "/game"),
      root(explicitRoot.isEmpty() ? managed + "/instances" : explicitRoot)
{
    load();
}

QString InstanceStore::directoryFor(const QString &id) const
{
    return root + '/' + id;
}

bool InstanceStore::load()
{
    readable = indexValid = false;
    const auto base = QFileInfo(path).absolutePath();
    const auto oldRoot = base + "/instances";
    QFile file(path);
    const QFileInfo info(path);
    if (info.isSymLink() || (info.exists() && !info.isFile())) return false;
    QJsonObject envelope;
    if (info.exists()) {
        if (!file.open(QIODevice::ReadOnly)) return false;
        envelope = QJsonDocument::fromJson(file.readAll()).object();
        const auto schema = envelope.value("schema").toInt();
        if (file.error() != QFile::NoError || schema < minimumSchemaVersion
            || schema > schemaVersion || !envelope.value("instances").isArray()) return false;
    }
    const auto saved = envelope.value("managedGameRoot");
    if (!saved.isUndefined() && !validRoot(saved.toString())) return false;
    managed = saved.toString(base + "/game");
    legacy = explicitRoot.isEmpty() && saved.isUndefined() && QFileInfo(oldRoot).isDir();
    root = explicitRoot.isEmpty() ? (legacy ? oldRoot : managed + "/instances") : explicitRoot;
    items.clear();
    chosen.clear();
    readable = indexValid = true;
    if (!info.exists()) return false;
    for (const auto &entry : envelope.value("instances").toArray()) {
        const auto object = entry.toObject();
        const auto id = object.value("id").toString();
        if (!validId(id) || indexOf(id) >= 0) continue;
        const auto name = object.value("name").toString().trimmed();
        const auto version = object.value("version").toString();
        const auto versionDirectory = object.value("versionDirectory").toString();
        const auto gameRoot = object.value("gameRoot").toString();
        const auto java = object.value("javaExecutable").toString();
        // 指定的运行时只作为路径保存：之后缺失或版本不符由启动前校验说明原因。
        const auto javaChoice = object.value("javaChoice").toString();
        if (name.isEmpty() || !printable(name) || version.isEmpty()
            || versionDirectory.isEmpty() || gameRoot.isEmpty() || java.isEmpty())
            continue;
        // directory 不采信文件内容：始终由实例根目录和 id 推导，避免手改文件越界删除。
        GameInstance item{id, name, version, directoryFor(id), versionDirectory, gameRoot, java,
                          javaChoice};
        item.group = sanitizedGroup(object.value("group").toString());
        item.icon = sanitizedIcon(object.value("icon").toString());
        item.notes = sanitizedNotes(object.value("notes").toString());
        item.useGlobalChecks = object.value("useGlobalChecks").toBool(true);
        item.verifyGame = object.value("verifyGame").toBool(true);
        item.verifyJava = object.value("verifyJava").toBool(true);
        // 组件数据：已保存的方案先宽容归一，再与实例的本机字段同步；旧索引没有
        // components 时由 components::current 从版本层元数据与 mods/ 自动补齐。
        const auto componentsValue = object.value("components");
        if (componentsValue.isObject())
            item.components = sanitizedPlan(components::fromJson(componentsValue.toObject()));
        item.components = components::current(item);
        const auto previousValue = object.value("previousComponents");
        if (object.value("hasPreviousComponents").toBool(false) && previousValue.isObject()) {
            auto previous = sanitizedPlan(components::fromJson(previousValue.toObject()));
            components::Plan normalized;
            QString previousError;
            if (validatePlan(previous, item.gameRoot, false, &normalized, &previousError)) {
                item.previousComponents = normalized;
                item.hasPreviousComponents = true;
            }
        }
        items.append(item);
    }
    const auto remembered = envelope.value("selected").toString();
    if (indexOf(remembered) >= 0) chosen = remembered;
    // 浏览仍容忍旧索引中的无效项，但不能迁移过滤后的列表。
    indexValid = items.size() == envelope.value("instances").toArray().size()
                 && remembered == chosen
                 && (!envelope.contains("selected") || envelope.value("selected").isString());
    return true;
}

bool InstanceStore::storageAvailable(QString *error) const
{
    if (!readable) {
        assignError(error, i18n::text("instance.store.error.index_unreadable"));
        return false;
    }
    if (!explicitRoot.isEmpty()) return true;
    // 自选位置经归并后一定有 instances/。可移动磁盘离线时不能在挂载点重建空目录。
    const auto defaultRoot = QFileInfo(path).absolutePath() + "/game";
    if (!safeDirectory(root) || !safeDirectory(managed)
        || (managed != defaultRoot && !QFileInfo(root).isDir())) {
        assignError(error, i18n::text("instance.store.error.game_directory_unavailable").arg(managed));
        return false;
    }
    return true;
}

bool InstanceStore::write(QString *error) const
{
    if (!storageAvailable(error)) return false;
    QJsonArray list;
    for (const auto &item : items) {
        // 组件方案里的本机字段始终与实例顶层字段保持一致。
        auto plan = item.components;
        plan.versionDirectory = item.versionDirectory;
        plan.javaExecutable = item.javaExecutable;
        plan.minecraft = item.gameVersion;
        QJsonObject entry{{QStringLiteral("id"), item.id},
                          {QStringLiteral("name"), item.name},
                          {QStringLiteral("version"), item.gameVersion},
                          {QStringLiteral("versionDirectory"), item.versionDirectory},
                          {QStringLiteral("gameRoot"), item.gameRoot},
                          {QStringLiteral("javaExecutable"), item.javaExecutable},
                          {QStringLiteral("javaChoice"), item.javaChoice},
                          {QStringLiteral("group"), item.group},
                          {QStringLiteral("icon"), item.icon},
                          {QStringLiteral("notes"), item.notes},
                          {QStringLiteral("useGlobalChecks"), item.useGlobalChecks},
                          {QStringLiteral("verifyGame"), item.verifyGame},
                          {QStringLiteral("verifyJava"), item.verifyJava},
                          {QStringLiteral("components"), components::toJson(plan)},
                          {QStringLiteral("hasPreviousComponents"), item.hasPreviousComponents}};
        if (item.hasPreviousComponents)
            entry.insert(QStringLiteral("previousComponents"),
                         components::toJson(item.previousComponents));
        list.append(entry);
    }
    QJsonObject envelope{{QStringLiteral("schema"), schemaVersion},
                               {QStringLiteral("selected"), chosen},
                               {QStringLiteral("instances"), list}};
    // 旧布局在确认之前不写新根标记；成功后即使备份存在也不再回退。
    if (!legacy && explicitRoot.isEmpty()) envelope.insert("managedGameRoot", managed);
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        assignError(error, i18n::text("instance.store.error.create_instance_data_directory").arg(info.absolutePath()));
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        assignError(error, i18n::text("instance.store.error.write_instance_data_file").arg(path));
        return false;
    }
    const auto data = QJsonDocument(envelope).toJson(QJsonDocument::Indented);
    if (file.write(data) != data.size() || !file.commit()) {
        assignError(error, i18n::text("instance.store.error.save_instance_data_file").arg(path));
        return false;
    }
    return true;
}

bool InstanceStore::relocate(const QString &target, QString *error)
{
    const auto fail = [error](const QString &message) {
        assignError(error, message);
        return false;
    };
    if (!indexValid || !explicitRoot.isEmpty())
        return fail(i18n::text("instance.store.error.cannot_migrate_index"));
    if (!storageAvailable(error)) return false;
    const bool inPlace = legacy && target == managed;
    if (!validRoot(target) || !safeDirectory(target) || !safeDirectory(managed)
        || !safeDirectory(root) || overlaps(target, root)
        || (!inPlace && overlaps(target, managed)))
        return fail(i18n::text("instance.store.error.invalid_migration_target"));

    InstanceStore next = *this;
    next.managed = target;
    next.root = target + "/instances";
    next.legacy = false;
    for (auto &item : next.items) {
        if (!QFileInfo(item.directory).isDir() || !validRoot(item.versionDirectory)
            || !validRoot(item.gameRoot) || !item.versionDirectory.startsWith(item.gameRoot + "/versions/"))
            return fail(i18n::text("instance.store.error.instance_directory_missing").arg(item.name));
        item.directory = next.directoryFor(item.id);
        const auto oldGame = item.gameRoot;
        if (oldGame == managed) item.gameRoot = target;
        else if (oldGame.startsWith(root + "/.games/"))
            item.gameRoot = next.root + oldGame.mid(root.size());
        else continue; // 保留本地导入时引用的外部游戏资源。
        item.versionDirectory = item.gameRoot + item.versionDirectory.mid(oldGame.size());
        // 组件方案与唯一前态快照里的版本目录随迁移一起改写；外部引用的路径不变。
        const auto remapPlan = [oldGame, &item](components::Plan &plan) {
            if (plan.versionDirectory == oldGame)
                plan.versionDirectory = item.gameRoot;
            else if (plan.versionDirectory.startsWith(oldGame + '/'))
                plan.versionDirectory = item.gameRoot + plan.versionDirectory.mid(oldGame.size());
        };
        remapPlan(item.components);
        if (item.hasPreviousComponents) remapPlan(item.previousComponents);
    }

    QMap<QString, QString> trees;
    for (const auto &name : QStringList{"versions", "assets", "libraries", ".launcher", "instances"}) {
        const bool instances = name == "instances";
        if (inPlace && !instances) continue;
        const QFileInfo dest(target + '/' + name);
        if (dest.exists() || dest.isSymLink())
            return fail(i18n::text("instance.store.error.migration_target_conflict").arg(dest.filePath()));
        const QFileInfo source(instances ? root : managed + '/' + name);
        if (instances || source.exists() || source.isSymLink()) trees.insert(name, source.filePath());
    }
    if (!QDir().mkpath(target)) return fail(i18n::text("instance.store.error.create_target_game_directory"));
    const QStorageInfo disk(target);
    qint64 available = disk.bytesAvailable();
    if (!disk.isReady() || disk.isReadOnly() || available <= 0)
        return fail(i18n::text("instance.store.error.target_disk_unavailable"));
    for (auto it = trees.cbegin(); it != trees.cend(); ++it) {
        if (!transferTree(it.value(), {}, available, managed, target))
            return fail(i18n::text("instance.store.error.tree_not_transferable").arg(it.value()));
    }

    QTemporaryDir stage(target + "/.move-XXXXXX");
    if (!stage.isValid()) return fail(i18n::text("instance.store.error.create_migration_staging_directory"));
    for (auto it = trees.cbegin(); it != trees.cend(); ++it) {
        if (!transferTree(it.value(), stage.filePath(it.key()), available, managed, target))
            return fail(i18n::text("instance.store.error.copy_or_verify_failed").arg(it.value()));
    }

    // 只发布完整目录；元数据是最后的切换点，失败时仅撤回本轮已发布的目录。
    QStringList published;
    for (auto it = trees.cbegin(); it != trees.cend(); ++it) {
        const auto dest = target + '/' + it.key();
        if (QFileInfo(dest).isSymLink() || !QDir().rename(stage.filePath(it.key()), dest)) {
            assignError(error, i18n::text("instance.store.error.write_target_directory").arg(dest));
            break;
        }
        published.append(it.key());
    }
    if (published.size() == trees.size() && next.write(error)) {
        *this = std::move(next);
        return true;
    }
    for (const auto &name : std::as_const(published))
        QDir().rename(target + '/' + name, stage.filePath(name));
    return false;
}

int InstanceStore::indexOf(const QString &id) const
{
    if (id.isEmpty()) return -1;
    for (int index = 0; index < items.size(); ++index) {
        if (items.at(index).id == id) return index;
    }
    return -1;
}

GameInstance InstanceStore::instance(const QString &id) const
{
    const auto index = indexOf(id);
    return index < 0 ? GameInstance{} : items.at(index);
}

GameInstance InstanceStore::selected() const
{
    return instance(chosen);
}

bool InstanceStore::hasSelection() const
{
    return indexOf(chosen) >= 0;
}

GameInstance InstanceStore::create(const InstanceRequest &request, QString *error)
{
    if (!storageAvailable(error)) return {};
    const QDir version(request.versionDirectory);
    const auto versionDirectory = version.absolutePath();
    if (request.versionDirectory.trimmed().isEmpty() || !QFileInfo(versionDirectory).isDir()) {
        assignError(error, i18n::text("instance.store.error.version_directory_not_found").arg(request.versionDirectory));
        return {};
    }
    // 游戏根目录同样是 versions 的父目录：与就绪检查和启动共用同一条推导。
    const auto gameRoot = mcmeta::gameRootFor(versionDirectory);
    if (gameRoot.isEmpty()) {
        assignError(error, i18n::text("instance.store.error.game_root_unknown"));
        return {};
    }
    const auto java = QFileInfo(request.javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile()) {
        assignError(error, i18n::text("instance.store.error.java_not_found").arg(request.javaExecutable));
        return {};
    }

    // 加载器层的目录名是 fabric-loader-…；实例记录的是它继承的游戏版本。
    mcmeta::LayeredVersion layered;
    const bool resolved = mcmeta::resolveVersion(versionDirectory, &layered);
    const auto gameVersion = resolved ? layered.baseId : QFileInfo(versionDirectory).fileName();
    auto baseName = request.name.trimmed();
    if (baseName.isEmpty()) baseName = gameVersion;
    if (baseName.size() > maxNameLength || !printable(baseName)) {
        assignError(error, i18n::text("instance.store.error.invalid_instance_name")
                               .arg(maxNameLength));
        return {};
    }

    // 同一版本的同名实例自动编号，保证列表里可以区分；id 与目录名保持唯一。
    auto name = baseName;
    for (int suffix = 2;; ++suffix) {
        bool used = false;
        for (const auto &item : items) {
            if (item.gameVersion == gameVersion && item.name == name) {
                used = true;
                break;
            }
        }
        if (!used) break;
        name = baseName + ' ' + QString::number(suffix);
    }

    auto id = slug(gameVersion) + '-' + slug(name);
    for (int suffix = 2; indexOf(id) >= 0 || QFileInfo::exists(directoryFor(id)); ++suffix)
        id = slug(gameVersion) + '-' + slug(name) + '-' + QString::number(suffix);

    // 组件方案：未给出的本机字段与加载器/OptiFine 由版本目录补齐；给出的字段必须
    // 与实例的版本目录、游戏版本、Java 与游戏根目录一致，防止把越界路径写进索引。
    components::Plan plan = request.components;
    if (plan.versionDirectory.isEmpty()) {
        plan.versionDirectory = versionDirectory;
    } else if (!QDir::isAbsolutePath(plan.versionDirectory)
               || QDir::cleanPath(plan.versionDirectory) != versionDirectory) {
        assignError(error, i18n::text("instance.store.error.plan_version_directory_mismatch"));
        return {};
    } else {
        plan.versionDirectory = versionDirectory;
    }
    if (plan.javaExecutable.isEmpty()) {
        plan.javaExecutable = java;
    } else if (!QDir::isAbsolutePath(plan.javaExecutable)
               || QFileInfo(plan.javaExecutable).absoluteFilePath() != java) {
        assignError(error, i18n::text("instance.store.error.plan_java_mismatch"));
        return {};
    } else {
        plan.javaExecutable = java;
    }
    if (plan.minecraft.isEmpty()) {
        plan.minecraft = gameVersion;
    } else if (plan.minecraft != gameVersion) {
        assignError(error, i18n::text("instance.store.error.plan_minecraft_mismatch"));
        return {};
    }
    if (plan.loader.isEmpty()) {
        const auto loaderKey = loaderKeyForName(layered.loaderName);
        plan.loader = loaderKey.isEmpty() ? QStringLiteral("none") : loaderKey;
        if (!loaderKey.isEmpty() && plan.loaderVersion.isEmpty())
            plan.loaderVersion = layered.loaderVersion;
    }
    if (plan.optiFine.isEmpty() && plan.disabledOptiFine.isEmpty() && plan.optiFineMod.isEmpty()) {
        const auto build = optiFineBuildFromLayered(layered, gameVersion);
        if (!build.isEmpty()) plan.optiFine = build;
    }
    {
        components::Plan normalized;
        QString planError;
        if (!validatePlan(plan, gameRoot, resolved, &normalized, &planError)) {
            assignError(error, planError);
            return {};
        }
        plan = normalized;
    }

    const auto directory = directoryFor(id);
    if (!QDir().mkpath(directory)) {
        assignError(error, i18n::text("instance.store.error.create_instance_directory").arg(directory));
        return {};
    }
    for (const auto &sub : {QStringLiteral("saves"), QStringLiteral("mods"),
                            QStringLiteral("config")}) {
        if (QDir().mkpath(directory + '/' + sub)) continue;
        QDir(directory).removeRecursively();
        assignError(error, i18n::text("instance.store.error.create_instance_subdirectory").arg(directory, sub));
        return {};
    }

    GameInstance created{id, name, gameVersion, directory, versionDirectory,
                         gameRoot, java, QString()};
    created.group = sanitizedGroup(request.group);
    created.icon = sanitizedIcon(request.icon);
    created.components = plan;
    const auto previous = chosen;
    items.append(created);
    chosen = id;
    if (!write(error)) {
        items.removeLast();
        chosen = previous;
        QDir(directory).removeRecursively();
        return {};
    }
    return created;
}

bool InstanceStore::select(const QString &id, QString *error)
{
    if (indexOf(id) < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    if (chosen == id) return true;
    const auto previous = chosen;
    chosen = id;
    if (!write(error)) {
        chosen = previous;
        return false;
    }
    return true;
}

bool InstanceStore::rememberJava(const QString &id, const QString &javaExecutable, QString *error)
{
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    const auto java = QFileInfo(javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile()) {
        assignError(error, i18n::text("instance.store.error.java_not_found").arg(javaExecutable));
        return false;
    }
    if (items.at(index).javaExecutable == java) return true;
    const auto previous = items.at(index);
    items[index].javaExecutable = java;
    items[index].components.javaExecutable = java;
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::designateJava(const QString &id, const QString &javaExecutable, QString *error)
{
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    const auto java = QFileInfo(javaExecutable).absoluteFilePath();
    if (!QFileInfo(java).isFile()) {
        assignError(error, i18n::text("instance.store.error.java_not_found").arg(javaExecutable));
        return false;
    }
    if (items.at(index).javaChoice == java && items.at(index).javaExecutable == java) return true;
    const auto previous = items.at(index);
    items[index].javaChoice = java;
    items[index].javaExecutable = java;
    items[index].components.javaExecutable = java;
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::clearJavaDesignation(const QString &id, QString *error)
{
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    if (items.at(index).javaChoice.isEmpty()) return true;
    const auto previous = items.at(index);
    items[index].javaChoice.clear();
    items[index].components.javaExecutable = items[index].javaExecutable;
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::update(const QString &id, const GameInstance &values, QString *error)
{
    if (!storageAvailable(error)) return false;
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    const auto name = values.name.trimmed();
    if (name.isEmpty() || name.size() > maxNameLength || !printable(name)) {
        assignError(error, i18n::text("instance.store.error.invalid_instance_name")
                               .arg(maxNameLength));
        return false;
    }
    const auto group = values.group.trimmed();
    if (group.size() > maxGroupLength || !printable(group)) {
        assignError(error, i18n::text("instance.store.error.invalid_group_name")
                               .arg(maxGroupLength));
        return false;
    }
    const auto icon = values.icon.trimmed();
    if (!validIcon(icon)) {
        assignError(error, i18n::text("instance.store.error.invalid_icon")
                               .arg(maxIconLength));
        return false;
    }
    if (values.notes.size() > maxNotesLength || !multilinePrintable(values.notes)) {
        assignError(error, i18n::text("instance.store.error.invalid_notes")
                               .arg(maxNotesLength));
        return false;
    }
    // javaChoice 为空表示取消指定；非空时只接受存在的可执行文件（兼容性核对由调用方负责）。
    QString javaChoice;
    if (!values.javaChoice.trimmed().isEmpty()) {
        javaChoice = QFileInfo(values.javaChoice).absoluteFilePath();
        if (!QFileInfo(javaChoice).isFile()) {
            assignError(error, i18n::text("instance.store.error.java_not_found").arg(values.javaChoice));
            return false;
        }
    }
    const auto previous = items.at(index);
    GameInstance next = previous;
    next.name = name;
    next.group = group;
    next.icon = icon;
    next.notes = values.notes;
    next.useGlobalChecks = values.useGlobalChecks;
    next.verifyGame = values.verifyGame;
    next.verifyJava = values.verifyJava;
    next.javaChoice = javaChoice;
    if (!javaChoice.isEmpty()) next.javaExecutable = javaChoice;
    // 组件方案里的 Java 与版本字段跟实例字段保持同步。
    next.components.versionDirectory = next.versionDirectory;
    next.components.javaExecutable = next.javaExecutable;
    next.components.minecraft = next.gameVersion;
    if (next.name == previous.name && next.group == previous.group && next.icon == previous.icon
        && next.notes == previous.notes && next.useGlobalChecks == previous.useGlobalChecks
        && next.verifyGame == previous.verifyGame && next.verifyJava == previous.verifyJava
        && next.javaChoice == previous.javaChoice && next.javaExecutable == previous.javaExecutable
        && next.components == previous.components)
        return true;
    items[index] = next;
    if (!write(error)) {
        items[index] = previous;
        return false;
    }
    return true;
}

bool InstanceStore::applyComponents(const QString &id, const components::Plan &plan, QString *error)
{
    if (!storageAvailable(error)) return false;
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    const auto old = items.at(index);
    const auto before = components::current(old);
    // 没有实际变化时直接成功，不清掉已有的前态（避免无操作覆盖可撤销的上一次变更）。
    components::Plan unchanged = plan;
    if (unchanged.versionDirectory.isEmpty()) unchanged.versionDirectory = old.versionDirectory;
    if (unchanged.javaExecutable.isEmpty()) unchanged.javaExecutable = old.javaExecutable;
    if (unchanged.minecraft.isEmpty()) unchanged.minecraft = old.gameVersion;
    if (unchanged.loader.isEmpty()) unchanged.loader = QStringLiteral("none");
    if (unchanged == before
        && old.javaChoice == (old.hasJavaChoice() ? old.javaExecutable : QString())) return true;

    components::Plan after;
    QString planError;
    if (!validatePlan(plan, old.gameRoot, true, &after, &planError)) {
        assignError(error, planError);
        return false;
    }
    GameInstance updated = old;
    updated.versionDirectory = after.versionDirectory;
    updated.gameVersion = after.minecraft;
    updated.javaExecutable = after.javaExecutable;
    // 已指定运行时的实例跟随到新运行时；跟随检查结果的实例保持未指定。
    updated.javaChoice = old.hasJavaChoice() ? after.javaExecutable : QString();
    updated.components = after;
    const bool planChanged = after != before;
    if (!planChanged && updated.javaChoice == old.javaChoice) return true;
    updated.previousComponents = before;
    updated.hasPreviousComponents = true;

    // 模组文件事务先于索引发布；索引写入失败时把旧文件放回原处。
    ModFileUndo undo;
    QString modError;
    if (!prepareModChange(old, before, after, &undo, &modError)) {
        assignError(error, modError);
        return false;
    }
    items[index] = updated;
    if (!write(error)) {
        undo.abort();
        items[index] = old;
        if (error && error->isEmpty()) *error = i18n::text("instance.store.error.save_instance_data");
        return false;
    }
    undo.commit();
    return true;
}

bool InstanceStore::rollbackComponents(const QString &id, QString *error)
{
    if (!storageAvailable(error)) return false;
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    const auto old = items.at(index);
    if (!old.hasPreviousComponents) {
        assignError(error, i18n::text("instance.store.error.no_component_change_to_undo"));
        return false;
    }
    const auto before = components::current(old);
    components::Plan after;
    QString planError;
    if (!validatePlan(old.previousComponents, old.gameRoot, true, &after, &planError)) {
        assignError(error, i18n::text("instance.store.error.undo_component_change_failed").arg(planError));
        return false;
    }
    GameInstance updated = old;
    updated.versionDirectory = after.versionDirectory;
    updated.gameVersion = after.minecraft;
    updated.javaExecutable = after.javaExecutable;
    // 只有当前实例仍处于「已指定」时才恢复指定；跟随检查结果的实例保持未指定。
    updated.javaChoice = old.hasJavaChoice() ? after.javaExecutable : QString();
    updated.components = after;
    updated.previousComponents = components::Plan{};
    updated.hasPreviousComponents = false;

    ModFileUndo undo;
    QString modError;
    if (!prepareModChange(old, before, after, &undo, &modError)) {
        assignError(error, modError);
        return false;
    }
    items[index] = updated;
    if (!write(error)) {
        undo.abort();
        items[index] = old;
        if (error && error->isEmpty()) *error = i18n::text("instance.store.error.save_instance_data");
        return false;
    }
    undo.commit();
    return true;
}

bool InstanceStore::remove(const QString &id, QString *error)
{
    if (!storageAvailable(error)) return false;
    const auto index = indexOf(id);
    if (index < 0) {
        assignError(error, i18n::text("instance.error.instance_not_saved"));
        return false;
    }
    const auto directory = directoryFor(id);
    const QFileInfo info(directory);
    if (info.isSymLink()) {
        if (!QFile::remove(directory)) {
            assignError(error, i18n::text("instance.store.error.delete_instance_directory").arg(directory));
            return false;
        }
    } else if (info.exists() && !QDir(directory).removeRecursively()) {
        assignError(error, i18n::text("instance.store.error.delete_instance_directory").arg(directory));
        return false;
    }

    const auto removed = items.takeAt(index);
    const auto previous = chosen;
    if (chosen == id) chosen.clear();
    if (!write(error)) {
        items.insert(index, removed);
        chosen = previous;
        return false;
    }
    // 共享内容从不在这里删除：游戏版本目录、assets/libraries 和 Java 运行时
    // 不属于实例，其他实例（以及重新创建的实例）仍然引用它们。
    return true;
}