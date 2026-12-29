#include "componentmanager_p.h"

#include <QCryptographicHash>
#include <QFile>
#include <QSet>

using namespace componentmanager_detail;

namespace componentmanager_detail {

QString canonicalLoader(const QString &key)
{
    const auto value = key.trimmed().toLower();
    return value.isEmpty() ? QStringLiteral("none") : value;
}

QString loaderKeyFromName(const QString &name)
{
    if (name == QLatin1String("Forge")) return QStringLiteral("forge");
    if (name == QLatin1String("NeoForge")) return QStringLiteral("neoforge");
    if (name == QLatin1String("Fabric Loader")) return QStringLiteral("fabric");
    if (name == QLatin1String("Quilt Loader")) return QStringLiteral("quilt");
    if (name == QLatin1String("LiteLoader")) return QStringLiteral("liteloader");
    if (name == QLatin1String("Legacy Fabric")) return QStringLiteral("legacyfabric");
    return {};
}

QString loaderDisplayName(const QString &key)
{
    const auto value = canonicalLoader(key);
    if (value == QStringLiteral("fabric")) return QStringLiteral("Fabric Loader");
    if (value == QStringLiteral("forge")) return QStringLiteral("Forge");
    if (value == QStringLiteral("neoforge")) return QStringLiteral("NeoForge");
    if (value == QStringLiteral("quilt")) return QStringLiteral("Quilt Loader");
    if (value == QStringLiteral("legacyfabric")) return QStringLiteral("Legacy Fabric");
    if (value == QStringLiteral("liteloader")) return QStringLiteral("LiteLoader");
    return QStringLiteral("原版");
}

QString normalizeLoaderVersion(const QString &loader, const QString &minecraft, const QString &raw)
{
    QString value = raw.trimmed();
    auto strip = [&value](const QString &prefix) {
        if (!prefix.isEmpty() && value.startsWith(prefix, Qt::CaseInsensitive)) value = value.mid(prefix.size());
    };
    auto stripMc = [&value, &minecraft]() {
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
    return value;
}

bool usesBootstrapData(const QJsonObject &data)
{
    if (data.value(QStringLiteral("mainClass")).toString().contains(QStringLiteral("bootstraplauncher"), Qt::CaseInsensitive))
        return true;
    for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
        const auto name = entry.toObject().value(QStringLiteral("name")).toString();
        if (name.startsWith(QStringLiteral("net.minecraftforge:forge:"))
            || name.startsWith(QStringLiteral("net.neoforged:neoforge:"))
            || name.startsWith(QStringLiteral("net.neoforged:forge:")))
            return true;
    }
    return false;
}

bool loaderNeedsBootstrap(const QString &loader, const QString &minecraft)
{
    const auto key = canonicalLoader(loader);
    if (key == QStringLiteral("neoforge")) return true;
    if (key != QStringLiteral("forge")) return false;
    // Forge 1.13 起由 BootstrapLauncher 启动（官方 patched 客户端从 library_directory
    // 读取，原版客户端 JAR 不进 classpath）；1.12.2 及更早用 launchwrapper。
    const auto mc = minecraft.trimmed();
    if (!mc.startsWith(QStringLiteral("1."))) return true;
    int minor = -1;
    for (int i = 2; i < mc.size(); ++i) {
        if (!mc.at(i).isDigit()) break;
        if (minor < 0) minor = 0;
        minor = minor * 10 + mc.at(i).digitValue();
    }
    if (minor < 0) return true;
    return minor >= 13;
}

QString pathFromValue(const QString &value)
{
    const auto text = value.trimmed();
    if (text.isEmpty()) return {};
    const QUrl url(text);
    if (url.isLocalFile()) return QDir::fromNativeSeparators(url.toLocalFile());
    return QDir::fromNativeSeparators(text);
}

QString patchKey(int index)
{
    return QStringLiteral("patch:") + QString::number(index);
}

bool parsePatchKey(const QString &key, int *index)
{
    if (!key.startsWith(QStringLiteral("patch:"))) return false;
    const auto number = key.mid(6);
    if (number.isEmpty() || number != QString::number(number.toInt())) return false;
    bool ok = false;
    const int value = number.toInt(&ok);
    if (!ok || value < 0) return false;
    if (index) *index = value;
    return true;
}

QString optiFineModFileName(const QString &minecraft, const QString &build)
{
    // 与 optifineinstall.cpp 的 Forge/NeoForge 组合受管模组文件名一致。
    return QStringLiteral("OptiFine-") + minecraft + QLatin1Char('_') + build + QStringLiteral(".jar");
}

bool safeFileName(const QString &name)
{
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..")) return false;
    if (name.contains('/') || name.contains('\\') || name.contains(':')) return false;
    if (!mcmeta::safeRelative(name)) return false;
    for (const QChar ch : name) {
        if (ch.unicode() < 0x20) return false;
    }
    return true;
}

bool inspectProfile(const QString &directory, Profile *profile)
{
    const QFileInfo info(directory);
    if (!info.isDir()) return false;
    mcmeta::LayeredVersion layered;
    if (!mcmeta::resolveVersion(directory, &layered)) return false;
    Profile p;
    p.directory = info.absoluteFilePath();
    QString id = layered.data.value(QStringLiteral("id")).toString().trimmed();
    if (id.isEmpty() || !mcmeta::safeRelative(id) || id.contains('/')) id = info.fileName();
    p.id = id;
    p.baseId = layered.baseId;
    if (p.baseId.isEmpty()) p.baseId = id;
    p.loader = loaderKeyFromName(layered.loaderName);
    if (!p.loader.isEmpty()) {
        p.loaderVersion = normalizeLoaderVersion(p.loader, p.baseId, layered.loaderVersion);
    }
    // 独立 OptiFine 的版本目录：<游戏版本>-OptiFine_<构建>（见 optifinemeta.cpp）。
    const QString marker = QStringLiteral("-OptiFine_");
    const int pos = p.id.indexOf(marker);
    if (pos > 0 && p.loader.isEmpty()) {
        const QString build = p.id.mid(pos + marker.size());
        const auto of = optiFineBuild(p.id.left(pos), build, build.contains(QStringLiteral("_pre")));
        if (of.isValid()) p.optiFine = build;
    }
    p.bootstrap = usesBootstrapData(layered.data);
    if (profile) *profile = p;
    return true;
}

QList<Profile> scanProfiles(const QString &gameRoot)
{
    QList<Profile> result;
    if (gameRoot.isEmpty()) return result;
    const QDir versions(QDir(gameRoot).filePath(QStringLiteral("versions")));
    if (!versions.exists()) return result;
    const auto entries = versions.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const auto &entry : entries) {
        Profile p;
        if (inspectProfile(entry.absoluteFilePath(), &p)) result.append(p);
    }
    return result;
}

const Profile *findLoaderProfile(const QList<Profile> &profiles, const QString &minecraft,
                                 const QString &loader, const QString &loaderVersion)
{
    const auto key = canonicalLoader(loader);
    if (key == QStringLiteral("none")) return nullptr;
    const auto want = normalizeLoaderVersion(key, minecraft, loaderVersion);
    const Profile *prefix = nullptr;
    for (const auto &p : profiles) {
        if (p.loader != key || p.baseId != minecraft) continue;
        if (p.loaderVersion == want) return &p;
        if (!prefix && !want.isEmpty() && !p.loaderVersion.isEmpty()
            && (p.loaderVersion.startsWith(want) || want.startsWith(p.loaderVersion)))
            prefix = &p;
    }
    return prefix;
}

const Profile *findOptiFineProfile(const QList<Profile> &profiles, const QString &minecraft,
                                   const QString &build)
{
    if (build.isEmpty()) return nullptr;
    const auto of = optiFineBuild(minecraft, build, build.contains(QStringLiteral("_pre")));
    for (const auto &p : profiles) {
        if (p.optiFine == build && p.baseId == minecraft) return &p;
        if (of.isValid() && p.id == of.fullId()) return &p;
    }
    return nullptr;
}

const Profile *findVanillaProfile(const QList<Profile> &profiles, const QString &minecraft)
{
    if (minecraft.isEmpty()) return nullptr;
    for (const auto &p : profiles) {
        if (p.id == minecraft && p.baseId == minecraft && p.loader.isEmpty()
            && p.optiFine.isEmpty())
            return &p;
    }
    return nullptr;
}

const Profile *findProfileByDirectory(const QList<Profile> &profiles, const QString &directory)
{
    if (directory.isEmpty()) return nullptr;
    const auto wanted = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    for (const auto &p : profiles) {
        if (QDir::cleanPath(p.directory) == wanted) return &p;
    }
    return nullptr;
}

QString baseDirectoryFor(const components::Plan &plan, const QList<Profile> &profiles,
                         const QString &gameRoot)
{
    mcmeta::LayeredVersion layered;
    if (!plan.versionDirectory.isEmpty() && mcmeta::resolveVersion(plan.versionDirectory, &layered)
        && QFileInfo(layered.baseDirectory).isDir())
        return QDir::cleanPath(QFileInfo(layered.baseDirectory).absoluteFilePath());
    if (const Profile *vanilla = findVanillaProfile(profiles, plan.minecraft)) return vanilla->directory;
    const QString fallback = QDir(gameRoot).filePath(QStringLiteral("versions/") + plan.minecraft);
    return QFileInfo(fallback).isDir() ? QDir::cleanPath(QFileInfo(fallback).absoluteFilePath()) : QString();
}

} // namespace componentmanager_detail

namespace componentmanager_detail {

QString gameRootFor(const GameInstance &instance, const components::Plan &plan)
{
    if (!instance.gameRoot.isEmpty()) return QDir::cleanPath(QFileInfo(instance.gameRoot).absoluteFilePath());
    if (!plan.versionDirectory.isEmpty()) {
        const auto root = mcmeta::gameRootFor(plan.versionDirectory);
        if (!root.isEmpty()) return QDir::cleanPath(QFileInfo(root).absoluteFilePath());
    }
    return {};
}

QJsonObject mergedVersionData(const components::Plan &plan, const QString &gameRoot)
{
    mcmeta::LayeredVersion layered;
    if (!plan.versionDirectory.isEmpty() && mcmeta::resolveVersion(plan.versionDirectory, &layered))
        return layered.data;
    if (!gameRoot.isEmpty() && !plan.minecraft.isEmpty()) {
        QJsonObject object;
        QString error;
        if (mcmeta::readObject(QDir(gameRoot).filePath(QStringLiteral("versions/") + plan.minecraft + '/'
                                                       + plan.minecraft + QStringLiteral(".json")),
                               &object, &error))
            return object;
    }
    return {};
}

bool effectiveBootstrap(const components::Plan &plan, const QList<Profile> &profiles)
{
    const QString loader = canonicalLoader(plan.loader);
    if (const Profile *current = findProfileByDirectory(profiles, plan.versionDirectory)) {
        if (loader == QStringLiteral("none") || current->loader == loader) return current->bootstrap;
    }
    return loader != QStringLiteral("none") && loaderNeedsBootstrap(loader, plan.minecraft);
}

QString profileTitle(const Profile &p)
{
    QStringList parts{QStringLiteral("Minecraft ") + p.baseId};
    if (!p.loader.isEmpty()) parts << loaderDisplayName(p.loader) + QLatin1Char(' ') + p.loaderVersion;
    if (!p.optiFine.isEmpty()) parts << QStringLiteral("OptiFine ") + p.optiFine;
    return parts.join(QStringLiteral(" · "));
}

int profileRank(const Profile &p)
{
    if (!p.loader.isEmpty()) return 1;
    if (!p.optiFine.isEmpty()) return 0;
    return 2;
}

QString shortHash(const QString &hash)
{
    return hash.left(12);
}

// 计算文件 SHA256（小写十六进制）；读取失败返回空串。
QString sha256HexOfFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (!digest.addData(&file)) return {};
    return QString::fromLatin1(digest.result().toHex());
}

// 实例内受管的补丁/替换 JAR 缓存是否可用于启用：blob 必须存在、是普通文件、
// 受管路径不含符号链接，且内容 SHA256 与记录一致。可用时返回空串，否则返回
// 给玩家的恢复提示（重新添加对应文件）。
QString coreArtifactProblem(const QString &instanceDir, const QString &hash, const QString &label)
{
    const QString artifact = components::artifactPath(instanceDir, hash);
    if (artifact.size() == 0)
        return QStringLiteral("%1 的记录哈希无效；请重新添加对应文件后再启用。").arg(label);
    const QStringList managedParts{QStringLiteral(".launcher"),
                                   QStringLiteral(".launcher/components"),
                                   QStringLiteral(".launcher/components/blobs")};
    for (const QString &part : managedParts) {
        if (QFileInfo(QDir(instanceDir).filePath(part)).isSymLink())
            return QStringLiteral("%1 的受管缓存路径是符号链接；请重新添加对应文件后再启用。").arg(label);
    }
    const QFileInfo info(artifact);
    if (info.isSymLink())
        return QStringLiteral("%1 的受管文件是符号链接；请重新添加对应文件后再启用。").arg(label);
    if (!info.isFile())
        return QStringLiteral("%1 的受管文件缺失；请重新添加对应文件后再启用。").arg(label);
    const QString actual = sha256HexOfFile(artifact);
    if (actual.size() == 0)
        return QStringLiteral("%1 的受管文件无法读取；请重新添加对应文件后再启用。").arg(label);
    if (actual != hash)
        return QStringLiteral("%1 的受管文件已损坏；请重新添加对应文件后再启用。").arg(label);
    return {};
}

} // namespace componentmanager_detail

namespace {

QVariantMap makeRow(const QString &key, const QString &name, const QString &version, bool enabled,
                    bool canToggle, bool canMoveUp, bool canMoveDown, bool canRemove,
                    bool canChange, const QString &detail)
{
    QVariantMap row;
    row.insert(QStringLiteral("key"), key);
    row.insert(QStringLiteral("name"), name);
    row.insert(QStringLiteral("version"), version);
    row.insert(QStringLiteral("enabled"), enabled);
    row.insert(QStringLiteral("canToggle"), canToggle);
    row.insert(QStringLiteral("canMoveUp"), canMoveUp);
    row.insert(QStringLiteral("canMoveDown"), canMoveDown);
    row.insert(QStringLiteral("canRemove"), canRemove);
    row.insert(QStringLiteral("canChange"), canChange);
    row.insert(QStringLiteral("detail"), detail);
    return row;
}

QVariantList buildRows(const components::Plan &plan, const QList<Profile> &profiles,
                       const QStringList &lwjglChoices, const QJsonObject &versionData)
{
    QVariantList rows;
    const bool bootstrap = effectiveBootstrap(plan, profiles);
    const QString bootHint = QStringLiteral("当前加载器通过 BootstrapLauncher 启动，客户端 JAR 不在 classpath，补丁与替换 JAR 无法生效。");

    // 基础 Minecraft：禁用与删除不可用。
    rows << makeRow(QStringLiteral("minecraft"), QStringLiteral("Minecraft"),
                    plan.minecraft.isEmpty() ? QStringLiteral("未知") : plan.minecraft, true,
                    false, false, false, false, true,
                    QStringLiteral("基础游戏版本，不能禁用或删除；可在安装面板更换版本。"));

    // 必要 LWJGL：禁用与删除不可用；可切到同代兼容版本或跟随版本。
    const QString nativeLwjgl = components::lwjglVersion(versionData);
    const bool lwjglSpecified = !plan.lwjgl.isEmpty();
    const QString lwjglShown = lwjglSpecified ? plan.lwjgl
        : (nativeLwjgl.isEmpty() ? QStringLiteral("未知") : nativeLwjgl);
    const QString lwjglDetail = lwjglSpecified
        ? QStringLiteral("已指定 LWJGL %1；必要运行库，不能禁用或删除。").arg(plan.lwjgl)
        : QStringLiteral("跟随版本默认%1；必要运行库，不能禁用或删除。")
              .arg(nativeLwjgl.isEmpty() ? QString() : QStringLiteral("（LWJGL %1）").arg(nativeLwjgl));
    rows << makeRow(QStringLiteral("lwjgl"), QStringLiteral("LWJGL"), lwjglShown, true, false, false,
                    false, false, !lwjglChoices.isEmpty() || lwjglSpecified, lwjglDetail);

    // 模组加载器：启用/禁用/移除可用；切换版本走安装面板。
    const QString activeLoader = canonicalLoader(plan.loader);
    const bool loaderActive = activeLoader != QStringLiteral("none");
    const QString disabledLoader = canonicalLoader(plan.disabledLoader);
    const bool loaderDisabled = !loaderActive && disabledLoader != QStringLiteral("none");
    const bool loaderPresent = loaderActive || loaderDisabled;
    const QString shownLoader = loaderActive ? activeLoader : disabledLoader;
    QString shownLoaderVersion = loaderActive ? plan.loaderVersion : plan.disabledLoaderVersion;
    if (loaderPresent) {
        shownLoaderVersion = normalizeLoaderVersion(shownLoader, plan.minecraft, shownLoaderVersion);
    }
    QString loaderVersion = QStringLiteral("未安装");
    if (loaderPresent) {
        loaderVersion = loaderDisplayName(shownLoader);
        if (!shownLoaderVersion.isEmpty()) loaderVersion += QLatin1Char(' ') + shownLoaderVersion;
        if (loaderDisabled) loaderVersion += QStringLiteral("（已禁用）");
    }
    QString loaderDetail;
    if (loaderActive) {
        loaderDetail = QStringLiteral("已启用；可禁用（保留以便恢复）或移除；切换加载器或版本请使用安装面板。");
    } else if (loaderDisabled) {
        loaderDetail = QStringLiteral("已禁用并保留；启用后恢复 %1%2；也可移除。")
                           .arg(loaderDisplayName(shownLoader),
                                shownLoaderVersion.isEmpty() ? QString() : QLatin1Char(' ') + shownLoaderVersion);
    } else {
        loaderDetail = QStringLiteral("未启用；可在安装面板选择加载器并安装。");
    }
    rows << makeRow(QStringLiteral("loader"), QStringLiteral("模组加载器"), loaderVersion,
                    loaderActive, loaderPresent, false, false, loaderPresent, true, loaderDetail);

    // OptiFine：启用/禁用/移除可用；独立或组合模式由加载器与受管模组决定。
    const bool optiFineActive = !plan.optiFine.isEmpty();
    const bool optiFineDisabled = !optiFineActive && !plan.disabledOptiFine.isEmpty();
    const bool optiFinePresent = optiFineActive || optiFineDisabled;
    const QString shownOptiFine = optiFineActive ? plan.optiFine : plan.disabledOptiFine;
    QString optiFineVersion = QStringLiteral("未安装");
    if (optiFinePresent) {
        optiFineVersion = shownOptiFine;
        if (optiFineDisabled) optiFineVersion += QStringLiteral("（已禁用）");
    }
    QString optiFineDetail;
    if (optiFineActive && loaderActive && (activeLoader == QStringLiteral("forge") || activeLoader == QStringLiteral("neoforge"))) {
        optiFineDetail = QStringLiteral("已启用（%1 组合模组，由实例 mods/ 下的受管 OptiFine 模组加载）；可禁用（保留以便恢复）或移除。")
                             .arg(loaderDisplayName(activeLoader));
    } else if (optiFineActive) {
        optiFineDetail = QStringLiteral("已启用（独立版本目录，不添加额外模组）；可禁用（保留以便恢复）或移除。");
    } else if (optiFineDisabled) {
        optiFineDetail = QStringLiteral("已禁用并保留；启用后恢复 OptiFine %1（组合模式需要受管的组合模组）。").arg(shownOptiFine);
    } else {
        optiFineDetail = QStringLiteral("未启用；可在安装面板选择 OptiFine 并安装（需要匹配的官方本地安装包或已缓存的官方安装包）。");
    }
    rows << makeRow(QStringLiteral("optifine"), QStringLiteral("OptiFine"), optiFineVersion,
                    optiFineActive, optiFinePresent, false, false, optiFinePresent, true, optiFineDetail);

    // 替换客户端 JAR：可切换、禁用、移除；Forge/NeoForge 的 BootstrapLauncher 下不能生效。
    const bool replacementSet = !plan.replacement.isEmpty();
    QString replacementVersion = QStringLiteral("未设置");
    if (replacementSet) {
        replacementVersion = !plan.replacementName.isEmpty()
            ? plan.replacementName : QStringLiteral("SHA256 ") + shortHash(plan.replacement);
        if (!plan.replacementEnabled) replacementVersion += QStringLiteral("（已禁用）");
    }
    const QString replacementDetail = bootstrap
        ? bootHint + QStringLiteral(" 可移除或禁用；切换加载器后再添加。")
        : (replacementSet
               ? QStringLiteral("以本地 JAR 整体替换客户端（SHA256 %1）；可禁用、移除或更换。").arg(shortHash(plan.replacement))
               : QStringLiteral("未设置；可选择本地 JAR 替换客户端。"));
    rows << makeRow(QStringLiteral("replacement"), QStringLiteral("替换客户端 JAR"),
                    replacementVersion, replacementSet && plan.replacementEnabled, replacementSet && !(bootstrap && !plan.replacementEnabled),
                    false, false, replacementSet, !bootstrap, replacementDetail);

    // 补丁：顺序即覆盖顺序，后者优先；支持上下移与禁用/移除。
    for (int index = 0; index < plan.patches.size(); ++index) {
        const auto &patch = plan.patches.at(index);
        const bool usable = !patch.hash.isEmpty();
        const QString name = patch.name.isEmpty()
            ? QStringLiteral("补丁 %1").arg(index + 1) : patch.name;
        const QString version = usable ? QStringLiteral("SHA256 ") + shortHash(patch.hash)
                                       : QStringLiteral("无效补丁");
        const QString detail = bootstrap
            ? bootHint + QStringLiteral(" 可移除；切换加载器后再启用。")
            : QStringLiteral("补丁 %1：覆盖客户端 JAR 中的同名条目；后列出的补丁优先。").arg(index + 1);
        rows << makeRow(patchKey(index), name, version, usable && patch.enabled,
                        usable && !(bootstrap && !patch.enabled), index > 0,
                        index + 1 < plan.patches.size(), true, false, detail);
    }
    return rows;
}

} // namespace

// ============================================================================
// 生命周期与注入
// ============================================================================

ComponentManager::ComponentManager(QObject *parent)
    : QObject(parent), d(std::make_unique<Private>())
{
    d->q = this;
}

ComponentManager::~ComponentManager() = default;

void ComponentManager::setStore(InstanceStore *store)
{
    d->store = store;
}

InstanceStore *ComponentManager::store() const
{
    return d->storePtr();
}

void ComponentManager::setInstaller(DownloadController *installer)
{
    if (d->installer == installer) return;
    if (d->installer) {
        QObject::disconnect(d->installer, nullptr, this, nullptr);
    }
    d->installer = installer;
    if (!installer) return;
    connect(installer, &DownloadController::installFinished, this, [this](bool ok) {
        d->onInstallFinished(ok);
    });
    connect(installer, &DownloadController::catalogChanged, this, [this] { d->onInstallerChanged(); });
    connect(installer, &DownloadController::selectionChanged, this, [this] { d->onInstallerChanged(); });
    connect(installer, &DownloadController::loadersChanged, this, [this] { d->onInstallerChanged(); });
    connect(installer, &DownloadController::optiFineChanged, this, [this] { d->onInstallerChanged(); });
    // 预览/安装可用性是 repair 自动启动依赖的真实状态；autoStart 待启动时由 onInstallerChanged 合并排队评估。
    connect(installer, &DownloadController::previewChanged, this, [this] { d->onInstallerChanged(); });
    connect(installer, &DownloadController::installAvailabilityChanged, this, [this] { d->onInstallerChanged(); });
}

DownloadController *ComponentManager::installer() const
{
    return d->installer;
}

void ComponentManager::setGuard(std::function<QString(const QString &id)> guard)
{
    d->guard = std::move(guard);
}

void ComponentManager::setUrlOpener(std::function<bool(const QUrl &)> opener)
{
    d->openUrl = std::move(opener);
    d->hasOpenUrl = static_cast<bool>(d->openUrl);
}

bool ComponentManager::busy() const { return d->busy; }
QString ComponentManager::activeId() const { return d->activeId; }
QString ComponentManager::error() const { return d->error; }
QString ComponentManager::errorOwnerId() const { return d->errorOwnerId; }
QString ComponentManager::status() const { return d->status; }
QString ComponentManager::statusOwnerId() const { return d->statusOwnerId; }
QVariantList ComponentManager::alternatives() const { return d->alternatives; }
QString ComponentManager::alternativesOwnerId() const { return d->alternativesOwnerId; }
QString ComponentManager::conflictOwnerId() const { return d->conflictOwnerId; }
QString ComponentManager::conflictReason() const { return d->conflictReason; }

// ============================================================================
// Private 基础
// ============================================================================

void ComponentManager::Private::setBusy(bool value)
{
    if (busy == value) return;
    busy = value;
    q->busyChanged();
}

void ComponentManager::Private::setActiveId(const QString &value)
{
    if (activeId == value) return;
    activeId = value;
    q->activeIdChanged();
}

void ComponentManager::Private::noteActor(const QString &id)
{
    currentActorId = id.trimmed();
}

void ComponentManager::Private::setError(const QString &value)
{
    // 空值只清除当前实例（或无人持有）的错误；其他实例的错误与归属保留，避免 B 的操作抹掉 A 的冲突说明。
    if (value.isEmpty()) {
        if (!error.isEmpty() && !currentActorId.isEmpty() && !errorOwnerId.isEmpty()
            && errorOwnerId != currentActorId)
            return;
        if (error.isEmpty() && errorOwnerId.isEmpty()) return;
        error.clear();
        errorOwnerId.clear();
        q->errorChanged();
        q->errorOwnerIdChanged();
        return;
    }
    const QString owner = currentActorId;
    if (error == value && errorOwnerId == owner) return;
    error = value;
    errorOwnerId = owner;
    q->errorChanged();
    q->errorOwnerIdChanged();
}

void ComponentManager::Private::setStatus(const QString &value)
{
    // 状态同属发起实例；空状态不覆盖其他实例保留的冲突说明。
    if (value.isEmpty()) {
        if (!status.isEmpty() && !currentActorId.isEmpty() && !statusOwnerId.isEmpty()
            && statusOwnerId != currentActorId)
            return;
        if (status.isEmpty() && statusOwnerId.isEmpty()) return;
        status.clear();
        statusOwnerId.clear();
        q->statusChanged();
        q->statusOwnerIdChanged();
        return;
    }
    const QString owner = currentActorId;
    if (status == value && statusOwnerId == owner) return;
    status = value;
    statusOwnerId = owner;
    q->statusChanged();
    q->statusOwnerIdChanged();
}

void ComponentManager::Private::setAlternatives(const QList<Alternative> &ops)
{
    alternativeOps = ops;
    QVariantList list;
    for (const auto &op : ops) {
        QVariantMap item;
        item.insert(QStringLiteral("title"), op.title);
        item.insert(QStringLiteral("description"), op.description);
        list << item;
    }
    const QString owner = ops.isEmpty() ? QString()
        : (!conflictOwnerId.isEmpty() ? conflictOwnerId : currentActorId);
    if (alternatives == list && alternativesOwnerId == owner && !ops.isEmpty()) return;
    const bool ownerChanged = alternativesOwnerId != owner;
    alternatives = list;
    alternativesOwnerId = owner;
    if (ownerChanged) q->alternativesOwnerIdChanged();
    q->alternativesChanged();
}

bool ComponentManager::Private::isConflictOwner(const QString &id) const
{
    return !id.isEmpty() && conflictOwnerId == id;
}

void ComponentManager::Private::applyConflictState(const QString &id, const Selection &pending,
                                                    const QString &reason,
                                                    const QList<Alternative> &candidates,
                                                    bool pendingForOffer)
{
    const bool ownerChanged = conflictOwnerId != id;
    const bool reasonChanged = conflictReason != reason;
    conflictPending = pending;
    conflictReason = reason;
    hasConflictPending = pendingForOffer;
    conflictOwnerId = id;
    if (ownerChanged) q->conflictOwnerIdChanged();
    if (reasonChanged) q->conflictReasonChanged();
    if (candidates.isEmpty()) {
        if (!alternatives.isEmpty() || !alternativeOps.isEmpty() || !alternativesOwnerId.isEmpty()) {
            alternatives.clear();
            alternativeOps.clear();
            const bool altOwnerChanged = !alternativesOwnerId.isEmpty();
            alternativesOwnerId.clear();
            if (altOwnerChanged) q->alternativesOwnerIdChanged();
            q->alternativesChanged();
        }
        return;
    }
    setAlternatives(candidates);
}

void ComponentManager::Private::setConflictFor(const QString &id, const Selection &pending,
                                               const QString &reason,
                                               const QList<Alternative> &candidates)
{
    applyConflictState(id, pending, reason, candidates, true);
}

void ComponentManager::Private::setSessionConflictFor(const QString &id, const Selection &pending,
                                                      const QString &reason,
                                                      const QList<Alternative> &candidates)
{
    // 会话内冲突：候选属于本会话实例，但 hasConflictPending 保持 false，
    // offerAlternatives 仍按安装器当前选择重算（玩家调整选择后候选应对应新选择）；同时保留冲突说明。
    setError(reason);
    applyConflictState(id, pending, reason, candidates, false);
}

bool ComponentManager::Private::reportConflict(const QString &id, const Selection &pending,
                                               const QString &reason,
                                               const QList<Alternative> &candidates)
{
    setError(reason);
    // 已有其他实例的待处理冲突时，不抢占/清除它的候选与冲突说明；本次只报告自己的失败原因。
    if (!conflictOwnerId.isEmpty() && conflictOwnerId != id) {
        setStatus(reason + (candidates.isEmpty()
            ? QStringLiteral(" 没有可证明兼容的备选，保留现状。")
            : QStringLiteral(" 当前冲突属于另一个实例，请先在发起实例中处理；本次操作保留现状。")));
        return false;
    }
    setConflictFor(id, pending, reason, candidates);
    if (!candidates.isEmpty())
        setStatus(QStringLiteral("存在冲突：%1 可选择兼容候选（换成兼容版本），或保留当前组件。").arg(reason));
    else
        setStatus(reason + QStringLiteral(" 没有可证明兼容的备选，保留现状。"));
    return false;
}

void ComponentManager::Private::clearConflictFor(const QString &id)
{
    // 冲突与候选只归发起实例：不匹配的实例调用绝不清理别人的冲突、候选与说明。
    const QString who = id.trimmed();
    const bool ownsConflict = conflictOwnerId.isEmpty() || conflictOwnerId == who;
    const bool ownsAlternatives = alternativesOwnerId.isEmpty() || alternativesOwnerId == who;
    if (!ownsConflict && !ownsAlternatives) return;
    bool conflictChanged = false;
    if (ownsConflict && (!conflictOwnerId.isEmpty() || hasConflictPending || !conflictReason.isEmpty())) {
        hasConflictPending = false;
        conflictPending = Selection{};
        conflictReason.clear();
        conflictOwnerId.clear();
        conflictChanged = true;
    }
    if (conflictChanged) {
        q->conflictOwnerIdChanged();
        q->conflictReasonChanged();
    }
    if (!ownsAlternatives) return;
    const bool hadAlternatives = !alternatives.isEmpty() || !alternativeOps.isEmpty() || !alternativesOwnerId.isEmpty();
    if (!hadAlternatives) return;
    alternatives.clear();
    alternativeOps.clear();
    const bool ownerChanged = !alternativesOwnerId.isEmpty();
    alternativesOwnerId.clear();
    if (ownerChanged) q->alternativesOwnerIdChanged();
    q->alternativesChanged();
}

void ComponentManager::Private::clearAlternatives()
{
    clearConflictFor(currentActorId);
}

bool ComponentManager::Private::loadInstance(const QString &id, GameInstance *instance,
                                             components::Plan *plan, QString *errorOut) const
{
    InstanceStore *s = storePtr();
    s->load();
    const auto found = s->instance(id);
    if (!found.isValid()) {
        if (errorOut) *errorOut = QStringLiteral("找不到游戏实例。");
        return false;
    }
    components::Plan current = components::current(found);
    if (current.minecraft.isEmpty()) current.minecraft = found.gameVersion;
    if (current.versionDirectory.isEmpty()) current.versionDirectory = found.versionDirectory;
    if (current.javaExecutable.isEmpty()) current.javaExecutable = found.javaExecutable;
    current.loader = canonicalLoader(current.loader);
    if (current.loader == QStringLiteral("none")) {
        current.loaderVersion.clear();
    }
    if (instance) *instance = found;
    if (plan) *plan = current;
    return true;
}

bool ComponentManager::Private::guardAllows(const QString &id)
{
    if (!guard) return true;
    const auto text = guard(id).trimmed();
    if (text.isEmpty()) return true;
    return fail(text);
}

bool ComponentManager::Private::fail(const QString &message)
{
    setError(message);
    setStatus(message);
    return false;
}

bool ComponentManager::Private::succeed(const QString &message)
{
    setError(QString());
    setStatus(message);
    return true;
}

bool ComponentManager::Private::applyPlan(const QString &id, const components::Plan &next,
                                          const QString &successStatus, bool *written)
{
    if (written) *written = false;
    QString storeError;
    if (!storePtr()->applyComponents(id, next, &storeError)) {
        const auto detail = !storeError.isEmpty() ? storeError : QStringLiteral("保存实例索引失败");
        return fail(QStringLiteral("无法保存组件变更：") + detail);
    }
    if (written) *written = true;
    setError(QString());
    setStatus(successStatus);
    q->changed(id);
    return true;
}

// ============================================================================
// 读取信息
// ============================================================================

QVariantMap ComponentManager::info(const QString &id) const
{
    GameInstance instance;
    components::Plan plan;
    if (!d->loadInstance(id, &instance, &plan, nullptr)) return {};
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    const QJsonObject versionData = mergedVersionData(plan, gameRoot);
    const QStringList lwjglChoices = versionData.isEmpty() || gameRoot.isEmpty()
        ? QStringList() : components::lwjglChoices(gameRoot, versionData);

    QVariantList localVersions;
    QList<Profile> candidates;
    const QString currentDir = QDir::cleanPath(QFileInfo(plan.versionDirectory).absoluteFilePath());
    // 本机已安装的版本 profile：同游戏版本在前；其他游戏版本的本地版本也可直接切换。
    for (const auto &p : profiles) {
        if (QDir::cleanPath(p.directory) == currentDir) continue;
        candidates << p;
    }
    const QString currentMinecraft = plan.minecraft;
    std::sort(candidates.begin(), candidates.end(), [&currentMinecraft](const Profile &a, const Profile &b) {
        const bool sameA = a.baseId == currentMinecraft, sameB = b.baseId == currentMinecraft;
        if (sameA != sameB) return sameA;
        const int ra = profileRank(a), rb = profileRank(b);
        if (ra != rb) return ra < rb;
        return profileTitle(a) < profileTitle(b);
    });
    for (const auto &p : candidates) {
        QVariantMap item;
        item.insert(QStringLiteral("title"), profileTitle(p));
        item.insert(QStringLiteral("path"), p.directory);
        localVersions << item;
    }

    QVariantMap map;
    map.insert(QStringLiteral("id"), instance.id);
    map.insert(QStringLiteral("name"), instance.name);
    map.insert(QStringLiteral("minecraft"), plan.minecraft);
    map.insert(QStringLiteral("loader"), canonicalLoader(plan.loader));
    map.insert(QStringLiteral("loaderVersion"), plan.loaderVersion);
    map.insert(QStringLiteral("optiFine"), plan.optiFine);
    map.insert(QStringLiteral("lwjgl"), plan.lwjgl);
    map.insert(QStringLiteral("hasRollback"), instance.hasPreviousComponents);
    map.insert(QStringLiteral("versionDirectory"), plan.versionDirectory);
    map.insert(QStringLiteral("instanceDirectory"), instance.directory);
    map.insert(QStringLiteral("librariesDirectory"),
               gameRoot.isEmpty() ? QString() : QDir(gameRoot).filePath(QStringLiteral("libraries")));
    map.insert(QStringLiteral("rows"), buildRows(plan, profiles, lwjglChoices, versionData));
    map.insert(QStringLiteral("lwjglChoices"), lwjglChoices);
    map.insert(QStringLiteral("localVersions"), localVersions);
    return map;
}

// ============================================================================
// 操作分发与只读操作
// ============================================================================

bool ComponentManager::action(const QString &id, const QString &op, const QString &key,
                              const QString &value)
{
    d->noteActor(id);
    const auto operation = op.trimmed().toLower();
    if (operation == QStringLiteral("reload")) return d->reload(id);
    if (operation == QStringLiteral("opengame")) return d->openDirectory(id, false);
    if (operation == QStringLiteral("openlibraries")) return d->openDirectory(id, true);
    if (d->busy) return d->fail(QStringLiteral("正在安装或修复组件，完成前不能修改组件。"));
    if (!d->guardAllows(id)) return false;
    if (d->session.active && !d->session.id.isEmpty() && d->session.id != id)
        return d->fail(QStringLiteral("另一个实例的安装面板正在使用，请先关闭后再操作。"));
    if (operation == QStringLiteral("toggle")) return d->toggle(id, key);
    if (operation == QStringLiteral("remove")) return d->remove(id, key);
    if (operation == QStringLiteral("up") || operation == QStringLiteral("down")) {
        int index = -1;
        if (!parsePatchKey(key, &index)) return d->fail(QStringLiteral("只能上下移动补丁行。"));
        return d->movePatch(id, index, operation == QStringLiteral("up"));
    }
    if (operation == QStringLiteral("patch")) return d->addPatch(id, value);
    if (operation == QStringLiteral("replace")) return d->replaceClient(id, value);
    if (operation == QStringLiteral("lwjgl")) return d->changeLwjgl(id, value);
    if (operation == QStringLiteral("localversion")) return d->adoptLocalVersion(id, value);
    if (operation == QStringLiteral("rollback")) {
        d->clearConflictFor(id);
        return d->rollback(id);
    }
    if (operation == QStringLiteral("repair")) return d->repair(id);
    return d->fail(QStringLiteral("不支持的操作：%1").arg(op));
}

bool ComponentManager::Private::reload(const QString &id)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    if (busy) {
        q->changed(id);
        return true;
    }
    clearConflictFor(id);
    succeed(QStringLiteral("已刷新实例组件信息。"));
    q->changed(id);
    return true;
}

bool ComponentManager::Private::openDirectory(const QString &id, bool libraries)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString gameRoot = gameRootFor(instance, plan);
    const QString target = libraries
        ? (gameRoot.isEmpty() ? QString() : QDir(gameRoot).filePath(QStringLiteral("libraries")))
        : instance.directory;
    if (target.isEmpty() || !QFileInfo(target).isDir()) {
        return fail(libraries ? QStringLiteral("找不到共享 libraries 目录：%1").arg(target)
                               : QStringLiteral("找不到实例目录：%1").arg(target));
    }
    const QUrl url = QUrl::fromLocalFile(target);
    const bool opened = hasOpenUrl ? openUrl(url) : QDesktopServices::openUrl(url);
    if (!opened) return fail(QStringLiteral("无法打开目录：%1").arg(QDir::toNativeSeparators(target)));
    return succeed(libraries ? QStringLiteral("已打开共享 libraries 目录。") : QStringLiteral("已打开实例目录。"));
}

bool ComponentManager::Private::rollback(const QString &id)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    if (!instance.hasPreviousComponents) return fail(QStringLiteral("没有可撤销的上次变更。"));
    QString storeError;
    if (!storePtr()->rollbackComponents(id, &storeError)) {
        const auto detail = !storeError.isEmpty() ? storeError : QStringLiteral("恢复上次组件失败");
        return fail(QStringLiteral("无法撤销上次变更：") + detail);
    }
    succeed(QStringLiteral("已撤销上次变更，恢复为变更前的组件。"));
    q->changed(id);
    return true;
}

// ============================================================================
// 组件操作：启用/禁用、移除、补丁、替换、LWJGL、本机版本
// ============================================================================

namespace {

QString loaderVersionText(const QString &loader, const QString &version)
{
    QString text = loaderDisplayName(loader);
    if (!version.isEmpty()) text += QLatin1Char(' ') + version;
    return text;
}

} // namespace

bool ComponentManager::Private::toggle(const QString &id, const QString &key)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString rowKey = key.trimmed();
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    clearConflictFor(id);

    if (rowKey == QStringLiteral("minecraft"))
        return fail(QStringLiteral("基础 Minecraft 不能禁用或删除。"));
    if (rowKey == QStringLiteral("lwjgl"))
        return fail(QStringLiteral("必要 LWJGL 不能禁用或删除；可切换同代兼容版本或跟随版本。"));

    const OptiFineCatalog *catalog = installer && installer->optiFineCatalog().loaded
        ? &installer->optiFineCatalog() : nullptr;

    // ---- 模组加载器 ----
    if (rowKey == QStringLiteral("loader")) {
        const QString activeLoader = canonicalLoader(plan.loader);
        const bool loaderActive = activeLoader != QStringLiteral("none");
        if (loaderActive) {
            // 禁用：切回原版（或已安装的独立 OptiFine 版本目录）。
            const QString baseDir = baseDirectoryFor(plan, profiles, gameRoot);
            if (baseDir.isEmpty() || !QFileInfo(baseDir).isDir()) {
                return fail(QStringLiteral("找不到原版 Minecraft %1 的版本目录，无法禁用加载器；请先修复或通过安装面板重新安装原版。").arg(plan.minecraft));
            }
            components::Plan next = plan;
            QString target = baseDir;
            const bool optiFineActive = !plan.optiFine.isEmpty();
            if (optiFineActive) {
                const bool combo = !plan.optiFineMod.isEmpty()
                    || !plan.optiFineHash.isEmpty()
                    || activeLoader == QStringLiteral("forge") || activeLoader == QStringLiteral("neoforge");
                if (combo) {
                    // 组合 OptiFine 依赖加载器：一并禁用并保留构建与受管模组，便于恢复。
                    next.disabledOptiFine = plan.optiFine;
                    next.optiFine.clear();
                    target = baseDir;
                } else {
                    const Profile *standalone = findOptiFineProfile(profiles, plan.minecraft, plan.optiFine);
                    if (standalone) {
                        target = standalone->directory;
                    } else {
                        next.disabledOptiFine = plan.optiFine;
                        next.optiFine.clear();
                        next.optiFineMod.clear();
                        next.optiFineHash.clear();
                        target = baseDir;
                    }
                }
            }
            next.versionDirectory = target;
            next.disabledLoader = activeLoader;
            next.disabledLoaderVersion = plan.loaderVersion;
            next.loader = QStringLiteral("none");
            next.loaderVersion.clear();
            const QString targetText = optiFineActive && next.optiFine.isEmpty()
                ? QStringLiteral("已禁用 %1，并同时禁用依赖它的 OptiFine %2（保留以便恢复）；当前使用 Minecraft %3。")
                      .arg(loaderDisplayName(activeLoader), plan.optiFine, plan.minecraft)
                : QStringLiteral("已禁用 %1 %2；当前使用 %3。")
                      .arg(loaderDisplayName(activeLoader), plan.loaderVersion,
                           next.optiFine.isEmpty()
                               ? QStringLiteral("独立 OptiFine %1").arg(next.optiFine)
                               : QStringLiteral("Minecraft ") + plan.minecraft);
            return applyPlan(id, next, targetText);
        }
        // 启用：从禁用槽恢复；需要已安装的同版本加载器 profile，组合 OptiFine 还需要受管模组缓存。
        const QString disabledLoader = canonicalLoader(plan.disabledLoader);
        if (disabledLoader == QStringLiteral("none")) {
            return fail(QStringLiteral("没有可恢复的模组加载器；请使用安装面板选择并安装。"));
        }
        const QString disabledVersion = normalizeLoaderVersion(disabledLoader, plan.minecraft, plan.disabledLoaderVersion);
        const Profile *loaderProfile = findLoaderProfile(profiles, plan.minecraft, disabledLoader, disabledVersion);
        if (!loaderProfile) {
            return fail(QStringLiteral("未找到已安装的 %1 版本目录；请使用安装面板安装后再启用。")
                            .arg(loaderVersionText(disabledLoader, disabledVersion)));
        }
        if (loaderProfile->bootstrap && components::hasCoreChange(plan)) return fail(bootstrapCoreMessage());
        const bool optiFineActive = !plan.optiFine.isEmpty();
        if (optiFineActive) {
            const bool comboLoader = disabledLoader == QStringLiteral("forge")
                || disabledLoader == QStringLiteral("neoforge");
            const bool hasCachedMod = !plan.optiFineMod.isEmpty() && safeFileName(plan.optiFineMod)
                && !plan.optiFineHash.isEmpty()
                && QFileInfo(components::artifactPath(instance.directory, plan.optiFineHash)).isFile();
            const auto of = optiFineBuild(plan.minecraft, plan.optiFine, plan.optiFine.contains(QStringLiteral("_pre")));
            const auto compat = evaluateOptiFineCombination(plan.minecraft, disabledLoader, disabledVersion, of, catalog);
            if (comboLoader && hasCachedMod && compat.installable()) {
                components::Plan next = plan;
                next.loader = disabledLoader;
                next.loaderVersion = disabledVersion;
                next.disabledLoader.clear();
                next.disabledLoaderVersion.clear();
                next.versionDirectory = loaderProfile->directory;
                return applyPlan(id, next,
                                 QStringLiteral("已启用 %1，并恢复 OptiFine %2 组合模组。")
                                     .arg(loaderVersionText(disabledLoader, disabledVersion), plan.optiFine));
            }
            // 冲突或需要安装组合模组：说明原因，提供兼容候选，保留现状。
            Selection pending{plan.minecraft, disabledLoader, disabledVersion, plan.optiFine};
            QString reason;
            if (!comboLoader) {
                reason = !compat.reason.isEmpty() ? compat.reason : compat.summary;
                if (reason.isEmpty())
                    reason = QStringLiteral("OptiFine %1 与 %2 没有发布方兼容依据。").arg(plan.optiFine, loaderDisplayName(disabledLoader));
            } else if (!compat.installable()) {
                reason = (!compat.reason.isEmpty() ? compat.reason : compat.summary)
                    + QStringLiteral(" 因此未启用 %1，实例保持原状。").arg(loaderDisplayName(disabledLoader));
            } else {
                reason = QStringLiteral("启用 %1 与 OptiFine %2 的组合需要受管的官方组合模组，当前实例缓存中没有可复用的受管模组；请通过安装面板安装并应用。")
                             .arg(loaderVersionText(disabledLoader, disabledVersion), plan.optiFine);
            }
            const auto candidates = candidatesFor(plan, pending, catalog, false);
            return reportConflict(id, pending, reason, candidates);
        }
        components::Plan next = plan;
        next.loader = disabledLoader;
        next.loaderVersion = disabledVersion;
        next.disabledLoader.clear();
        next.disabledLoaderVersion.clear();
        next.versionDirectory = loaderProfile->directory;
        return applyPlan(id, next, QStringLiteral("已启用 %1。").arg(loaderVersionText(disabledLoader, disabledVersion)));
    }

    // ---- OptiFine ----
    if (rowKey == QStringLiteral("optifine")) {
        const bool optiFineActive = !plan.optiFine.isEmpty();
        const QString loader = canonicalLoader(plan.loader);
        const bool loaderActive = loader != QStringLiteral("none");
        if (optiFineActive) {
            // 禁用：保留构建与受管组合模组信息，切回加载器目录或原版目录。
            components::Plan next = plan;
            next.disabledOptiFine = plan.optiFine;
            next.optiFine.clear();
            if (!loaderActive) {
                const QString baseDir = baseDirectoryFor(plan, profiles, gameRoot);
                if (baseDir.isEmpty() || !QFileInfo(baseDir).isDir()) {
                    return fail(QStringLiteral("找不到原版 Minecraft %1 的版本目录，无法禁用 OptiFine；请先修复或通过安装面板重新安装原版。").arg(plan.minecraft));
                }
                next.versionDirectory = baseDir;
                next.optiFineMod.clear();
                next.optiFineHash.clear();
            } else {
                const Profile *loaderProfile = findLoaderProfile(profiles, plan.minecraft, loader, plan.loaderVersion);
                if (loaderProfile) next.versionDirectory = loaderProfile->directory;
            }
            return applyPlan(id, next, QStringLiteral("已禁用 OptiFine %1（保留以便恢复）；当前使用 %2。")
                                             .arg(plan.optiFine,
                                                  loaderActive ? loaderVersionText(loader, plan.loaderVersion)
                                                               : QStringLiteral("Minecraft ") + plan.minecraft));
        }
        // 启用：从禁用槽恢复。
        const QString build = plan.disabledOptiFine;
        if (build.isEmpty()) {
            return fail(QStringLiteral("没有可恢复的 OptiFine；请使用安装面板选择并安装。"));
        }
        const auto of = optiFineBuild(plan.minecraft, build, build.contains(QStringLiteral("_pre")));
        if (loaderActive) {
            const bool comboLoader = loader == QStringLiteral("forge") || loader == QStringLiteral("neoforge");
            const bool hasCachedMod = !plan.optiFineMod.isEmpty() && safeFileName(plan.optiFineMod)
                && !plan.optiFineHash.isEmpty()
                && QFileInfo(components::artifactPath(instance.directory, plan.optiFineHash)).isFile();
            const auto compat = evaluateOptiFineCombination(plan.minecraft, loader, plan.loaderVersion, of, catalog);
            if (comboLoader && hasCachedMod && compat.installable()) {
                components::Plan next = plan;
                next.optiFine = build;
                next.disabledOptiFine.clear();
                return applyPlan(id, next, QStringLiteral("已启用 OptiFine %1（%2 组合模组）。")
                                                 .arg(build, loaderDisplayName(loader)));
            }
            Selection pending{plan.minecraft, loader, plan.loaderVersion, build};
            QString reason;
            if (!comboLoader) {
                reason = !compat.reason.isEmpty() ? compat.reason : compat.summary;
                if (reason.isEmpty())
                    reason = QStringLiteral("OptiFine %1 与 %2 没有发布方兼容依据。").arg(build, loaderDisplayName(loader));
            } else if (!compat.installable()) {
                reason = (!compat.reason.isEmpty() ? compat.reason : compat.summary)
                    + QStringLiteral(" 因此未启用 OptiFine %1，实例保持原状。").arg(build);
            } else {
                reason = QStringLiteral("启用 OptiFine %1 的 %2 组合需要受管的官方组合模组，当前实例缓存中没有可复用的受管模组；请通过安装面板安装并应用。")
                             .arg(build, loaderDisplayName(loader));
            }
            const auto candidates = candidatesFor(plan, pending, catalog, false);
            return reportConflict(id, pending, reason, candidates);
        }
        // 独立 OptiFine：需要已安装的独立版本目录。
        const Profile *standalone = findOptiFineProfile(profiles, plan.minecraft, build);
        if (!standalone) {
            Selection pending{plan.minecraft, QStringLiteral("none"), QString(), build};
            const auto candidates = candidatesFor(plan, pending, catalog, false);
            const QString reason = QStringLiteral("独立 OptiFine %1 的版本目录尚未安装；请通过安装面板安装后再启用。").arg(build);
            return reportConflict(id, pending, reason, candidates);
        }
        components::Plan next = plan;
        next.optiFine = build;
        next.disabledOptiFine.clear();
        next.versionDirectory = standalone->directory;
        next.optiFineMod.clear();
        next.optiFineHash.clear();
        return applyPlan(id, next, QStringLiteral("已启用独立 OptiFine %1（版本目录 %2）。")
                                         .arg(build, standalone->id));
    }

    // ---- 替换客户端 JAR ----
    if (rowKey == QStringLiteral("replacement")) {
        if (plan.replacement.isEmpty()) return fail(QStringLiteral("当前没有设置替换客户端 JAR；请选择一个本地 JAR。"));
        if (plan.replacementEnabled) {
            components::Plan next = plan;
            next.replacementEnabled = false;
            return applyPlan(id, next, QStringLiteral("已禁用替换客户端 JAR；禁用项保留在实例组件中但不参与运行。"));
        }
        if (effectiveBootstrap(plan, profiles)) return fail(bootstrapCoreMessage() + QStringLiteral(" 未启用替换 JAR。"));
        const QString replacementLabel = QStringLiteral("替换客户端 JAR %1")
            .arg(plan.replacementName.size() > 0 ? plan.replacementName : shortHash(plan.replacement));
        const QString replacementProblem =
            coreArtifactProblem(instance.directory, plan.replacement, replacementLabel);
        if (replacementProblem.size() > 0) return fail(replacementProblem);
        components::Plan next = plan;
        next.replacementEnabled = true;
        return applyPlan(id, next, QStringLiteral("已启用替换客户端 JAR：%1。")
                                         .arg(!plan.replacementName.isEmpty() ? plan.replacementName : plan.replacement));
    }

    // ---- 补丁 ----
    int patchIndex = -1;
    if (parsePatchKey(rowKey, &patchIndex)) {
        if (patchIndex < 0 || patchIndex >= plan.patches.size()) return fail(QStringLiteral("补丁不存在：%1").arg(rowKey));
        const auto &patch = plan.patches.at(patchIndex);
        if (patch.hash.isEmpty()) return fail(QStringLiteral("补丁缺少有效内容，不能启用。"));
        if (patch.enabled) {
            components::Plan next = plan;
            next.patches[patchIndex].enabled = false;
            return applyPlan(id, next, QStringLiteral("已禁用补丁 %1；禁用项不参与客户端 JAR 合成。").arg(patch.name));
        }
        if (effectiveBootstrap(plan, profiles)) return fail(bootstrapCoreMessage() + QStringLiteral(" 未启用补丁。"));
        const QString patchLabel = QStringLiteral("补丁 %1")
            .arg(patch.name.size() > 0 ? patch.name : shortHash(patch.hash));
        const QString patchProblem = coreArtifactProblem(instance.directory, patch.hash, patchLabel);
        if (patchProblem.size() > 0) return fail(patchProblem);
        components::Plan next = plan;
        next.patches[patchIndex].enabled = true;
        return applyPlan(id, next, QStringLiteral("已启用补丁 %1（后列出的补丁优先）。").arg(patch.name));
    }

    return fail(QStringLiteral("未知的组件行：%1").arg(key));
}

bool ComponentManager::Private::remove(const QString &id, const QString &key)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString rowKey = key.trimmed();
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    clearConflictFor(id);

    if (rowKey == QStringLiteral("minecraft"))
        return fail(QStringLiteral("基础 Minecraft 不能禁用或删除。"));
    if (rowKey == QStringLiteral("lwjgl"))
        return fail(QStringLiteral("必要 LWJGL 不能禁用或删除。"));

    if (rowKey == QStringLiteral("loader")) {
        const QString loader = canonicalLoader(plan.loader);
        if (loader == QStringLiteral("none")) return fail(QStringLiteral("当前没有模组加载器可移除。"));
        const QString baseDir = baseDirectoryFor(plan, profiles, gameRoot);
        if (baseDir.isEmpty() || !QFileInfo(baseDir).isDir()) {
            return fail(QStringLiteral("找不到原版 Minecraft %1 的版本目录，无法移除加载器；请先修复或通过安装面板重新安装原版。").arg(plan.minecraft));
        }
        components::Plan next = plan;
        QString target = baseDir;
        bool optiFineRemoved = false;
        if (!plan.optiFine.isEmpty()) {
            const bool combo = !plan.optiFineMod.isEmpty()
                || !plan.optiFineHash.isEmpty()
                || loader == QStringLiteral("forge") || loader == QStringLiteral("neoforge");
            if (combo) {
                // 组合 OptiFine 依赖加载器，移除加载器时一并移除（受管模组会从 mods/ 删除）。
                next.optiFine.clear();
                next.disabledOptiFine.clear();
                next.optiFineMod.clear();
                next.optiFineHash.clear();
                optiFineRemoved = true;
                target = baseDir;
            } else {
                const Profile *standalone = findOptiFineProfile(profiles, plan.minecraft, plan.optiFine);
                if (standalone) {
                    target = standalone->directory;
                } else {
                    next.optiFine.clear();
                    next.disabledOptiFine.clear();
                    next.optiFineMod.clear();
                    next.optiFineHash.clear();
                    optiFineRemoved = true;
                    target = baseDir;
                }
            }
        }
        next.loader = QStringLiteral("none");
        next.loaderVersion.clear();
        next.disabledLoader.clear();
        next.disabledLoaderVersion.clear();
        next.versionDirectory = target;
        return applyPlan(id, next,
                         optiFineRemoved
                             ? QStringLiteral("已移除 %1，并一并移除依赖它的 OptiFine 组合模组；当前使用 Minecraft %2。")
                                   .arg(loaderDisplayName(loader), plan.minecraft)
                             : QStringLiteral("已移除 %1（共用版本目录保留给其他实例）；当前使用 %2。")
                                   .arg(loaderDisplayName(loader),
                                        !next.optiFine.isEmpty()
                                            ? QStringLiteral("独立 OptiFine %1").arg(next.optiFine)
                                            : QStringLiteral("Minecraft ") + plan.minecraft));
    }

    if (rowKey == QStringLiteral("optifine")) {
        const bool anything = !plan.optiFine.isEmpty() || !plan.disabledOptiFine.isEmpty()
            || !plan.optiFineMod.isEmpty() || !plan.optiFineHash.isEmpty();
        if (!anything) return fail(QStringLiteral("当前没有可移除的 OptiFine。"));
        components::Plan next = plan;
        const bool wasActive = !plan.optiFine.isEmpty();
        const QString build = wasActive ? plan.optiFine : plan.disabledOptiFine;
        next.optiFine.clear();
        next.disabledOptiFine.clear();
        next.optiFineMod.clear();
        next.optiFineHash.clear();
        if (wasActive && canonicalLoader(plan.loader) == QStringLiteral("none")) {
            const QString baseDir = baseDirectoryFor(plan, profiles, gameRoot);
            if (baseDir.isEmpty() || !QFileInfo(baseDir).isDir()) {
                return fail(QStringLiteral("找不到原版 Minecraft %1 的版本目录，无法移除 OptiFine；请先修复原版。").arg(plan.minecraft));
            }
            next.versionDirectory = baseDir;
        }
        return applyPlan(id, next,
                         !build.isEmpty() ? QStringLiteral("已移除 OptiFine；缓存保留供以后使用。")
                                                       : QStringLiteral("已移除 OptiFine 组件；当前没有 OptiFine。"));
    }

    if (rowKey == QStringLiteral("replacement")) {
        if (plan.replacement.isEmpty()) return fail(QStringLiteral("当前没有替换客户端 JAR 可移除。"));
        components::Plan next = plan;
        next.replacement.clear();
        next.replacementName.clear();
        next.replacementEnabled = true;
        return applyPlan(id, next, QStringLiteral("已移除替换客户端 JAR；缓存保留供以后使用。"));
    }

    int patchIndex = -1;
    if (parsePatchKey(rowKey, &patchIndex)) {
        if (patchIndex < 0 || patchIndex >= plan.patches.size()) return fail(QStringLiteral("补丁不存在：%1").arg(rowKey));
        components::Plan next = plan;
        const QString name = next.patches.at(patchIndex).name.isEmpty()
            ? QStringLiteral("补丁 %1").arg(patchIndex + 1) : next.patches.at(patchIndex).name;
        next.patches.removeAt(patchIndex);
        return applyPlan(id, next, QStringLiteral("已移除补丁 %1；缓存保留供以后使用。").arg(name));
    }

    return fail(QStringLiteral("未知的组件行：%1").arg(key));
}

bool ComponentManager::Private::movePatch(const QString &id, int index, bool up)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    if (index < 0 || index >= plan.patches.size()) return fail(QStringLiteral("补丁不存在：patch:%1").arg(index));
    if (up && index == 0) return fail(QStringLiteral("补丁已在最前，无法上移。"));
    if (!up && index + 1 >= plan.patches.size()) return fail(QStringLiteral("补丁已在最后，无法下移。"));
    components::Plan next = plan;
    next.patches.swapItemsAt(index, up ? index - 1 : index + 1);
    return applyPlan(id, next, QStringLiteral("已调整补丁顺序：补丁 %1 移到第 %2 位；后列出的补丁优先。")
                                     .arg(index + 1).arg(up ? index : index + 2));
}

bool ComponentManager::Private::addPatch(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    const QString rawValue = value.trimmed();
    const QUrl selectedUrl(rawValue);
    const QString rawScheme = selectedUrl.scheme();
    if (selectedUrl.isValid() && rawScheme.size() > 1
        && (rawScheme.compare(QStringLiteral("file"), Qt::CaseInsensitive) == 0
            || rawValue.contains(QStringLiteral("://")))) {
        const QString host = selectedUrl.host();
        const bool localHost = host.size() == 0
            || host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
        if (!selectedUrl.isLocalFile() || !localHost || selectedUrl.hasQuery() || selectedUrl.hasFragment())
            return fail(QStringLiteral("只接受本机普通文件，不支持该地址：%1").arg(rawValue));
    }
    const QString path = pathFromValue(value);
    if (path.size() == 0) return fail(QStringLiteral("请选择要添加的补丁 JAR。"));
    const QFileInfo file(path);
    if (file.isSymLink())
        return fail(QStringLiteral("只接受本机普通文件，不接受符号链接：%1").arg(path));
    if (!file.isFile()) return fail(QStringLiteral("找不到补丁文件：%1").arg(path));
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    if (effectiveBootstrap(plan, profiles)) return fail(bootstrapCoreMessage() + QStringLiteral(" 补丁未添加。"));
    // 同哈希补丁若已在列表中且受管缓存缺失/损坏，重新选择同一 JAR 属于补缓存，
    // 不是重复添加；先记下恢复前的缓存状态，导入后再决定恢复或按原规则拒绝。
    const QString sourceHash = sha256HexOfFile(file.absoluteFilePath());
    int existingIndex = -1;
    for (int i = 0; i < plan.patches.size(); ++i) {
        if (sourceHash.size() > 0 && plan.patches.at(i).hash == sourceHash) {
            existingIndex = i;
            break;
        }
    }
    const QString existingLabel = existingIndex >= 0
        ? QStringLiteral("补丁 %1").arg(plan.patches.at(existingIndex).name.size() > 0
                                            ? plan.patches.at(existingIndex).name
                                            : shortHash(sourceHash))
        : QString();
    const bool existingBroken = existingIndex >= 0
        && coreArtifactProblem(instance.directory, sourceHash, existingLabel).size() > 0;
    // 受管缓存的安全校验与恢复（含 blob 自身是符号链接时只移除链接入口再写回普通
    // 文件）集中在 importArtifact；这里不删除任何文件，也不跟随链接。
    QString hash;
    QString importError;
    if (!components::importArtifact(instance.directory, file.absoluteFilePath(), &hash, &importError)) {
        return fail(!importError.isEmpty() ? QStringLiteral("无法导入补丁：") + importError
                                                  : QStringLiteral("无法导入补丁：文件不是可用的 JAR/ZIP。"));
    }
    if (existingIndex >= 0) {
        // 缓存原本正常：按原规则拒绝重复添加。
        if (!existingBroken) return fail(QStringLiteral("该补丁已在列表中：%1").arg(file.fileName()));
        // 缓存原本缺失/损坏/是符号链接：导入已补回，核对后报告恢复，不改启用状态与历史。
        const QString restoreProblem = coreArtifactProblem(instance.directory, hash, existingLabel);
        if (restoreProblem.size() > 0) return fail(restoreProblem);
        return succeed(QStringLiteral("已恢复补丁 %1 的缓存（SHA256 %2）；启用状态未改动，可重新启用。")
                           .arg(existingLabel, shortHash(hash)));
    }
    components::Patch patch;
    patch.hash = hash;
    patch.name = file.fileName().isEmpty() ? QStringLiteral("补丁.jar") : file.fileName();
    patch.enabled = true;
    components::Plan next = plan;
    next.patches.append(patch);
    return applyPlan(id, next, QStringLiteral("已添加补丁 %1（SHA256 %2）；后列出的补丁优先。")
                                     .arg(patch.name, shortHash(hash)));
}

bool ComponentManager::Private::replaceClient(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    const QString rawValue = value.trimmed();
    const QUrl selectedUrl(rawValue);
    const QString rawScheme = selectedUrl.scheme();
    if (selectedUrl.isValid() && rawScheme.size() > 1
        && (rawScheme.compare(QStringLiteral("file"), Qt::CaseInsensitive) == 0
            || rawValue.contains(QStringLiteral("://")))) {
        const QString host = selectedUrl.host();
        const bool localHost = host.size() == 0
            || host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0;
        if (!selectedUrl.isLocalFile() || !localHost || selectedUrl.hasQuery() || selectedUrl.hasFragment())
            return fail(QStringLiteral("只接受本机普通文件，不支持该地址：%1").arg(rawValue));
    }
    const QString path = pathFromValue(value);
    if (path.size() == 0) return fail(QStringLiteral("请选择要替换客户端的本地 JAR。"));
    const QFileInfo file(path);
    if (file.isSymLink())
        return fail(QStringLiteral("只接受本机普通文件，不接受符号链接：%1").arg(path));
    if (!file.isFile()) return fail(QStringLiteral("找不到替换 JAR 文件：%1").arg(path));
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    if (effectiveBootstrap(plan, profiles)) return fail(bootstrapCoreMessage() + QStringLiteral(" 替换 JAR 未设置。"));
    QString hash;
    QString importError;
    if (!components::importArtifact(instance.directory, file.absoluteFilePath(), &hash, &importError)) {
        return fail(!importError.isEmpty() ? QStringLiteral("无法导入替换 JAR：") + importError
                                                  : QStringLiteral("无法导入替换 JAR：文件不是可用的 JAR/ZIP。"));
    }
    components::Plan next = plan;
    next.replacement = hash;
    next.replacementName = file.fileName().isEmpty() ? QStringLiteral("客户端替换.jar") : file.fileName();
    next.replacementEnabled = true;
    if (next == plan) return succeed(QStringLiteral("替换客户端 JAR 未变化。"));
    return applyPlan(id, next, QStringLiteral("已设置替换客户端 JAR：%1（SHA256 %2）；替换在实例内生效，共享原版 JAR 不变。")
                                     .arg(next.replacementName, shortHash(hash)));
}

bool ComponentManager::Private::changeLwjgl(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    const QString gameRoot = gameRootFor(instance, plan);
    const QJsonObject versionData = mergedVersionData(plan, gameRoot);
    const QStringList choices = versionData.isEmpty() || gameRoot.isEmpty()
        ? QStringList() : components::lwjglChoices(gameRoot, versionData);
    const QString wanted = value.trimmed();
    if (wanted.isEmpty()) {
        if (plan.lwjgl.isEmpty()) return succeed(QStringLiteral("LWJGL 已跟随版本默认。"));
        components::Plan next = plan;
        next.lwjgl.clear();
        return applyPlan(id, next, QStringLiteral("已恢复 LWJGL 跟随版本默认。"));
    }
    if (wanted == plan.lwjgl) return succeed(QStringLiteral("LWJGL 已是 %1。").arg(wanted));
    if (!choices.contains(wanted)) {
        return fail(QStringLiteral("不能把 LWJGL 切到 %1：只可选择本机已核对可用的同代兼容版本（%2），或传空串跟随版本。")
                        .arg(wanted, choices.isEmpty() ? QStringLiteral("当前没有可用候选")
                                                              : choices.join(QStringLiteral("、"))));
    }
    components::Plan next = plan;
    next.lwjgl = wanted;
    return applyPlan(id, next, QStringLiteral("已切换 LWJGL 到 %1（同代兼容、本机文件齐全；仅影响本实例）。").arg(wanted));
}

bool ComponentManager::Private::adoptLocalVersion(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    QString loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    const QString raw = pathFromValue(value);
    if (raw.isEmpty()) return fail(QStringLiteral("请选择本机已安装的版本目录。"));
    const QString gameRoot = gameRootFor(instance, plan);
    if (gameRoot.isEmpty()) return fail(QStringLiteral("无法确定游戏目录，不能采用本机版本。"));
    QFileInfo dirInfo(raw);
    if (!dirInfo.isDir()) return fail(QStringLiteral("找不到本机版本目录：%1").arg(raw));
    const QString dir = QDir::cleanPath(dirInfo.absoluteFilePath());
    const QString versionsRoot = QDir::cleanPath(QDir(gameRoot).filePath(QStringLiteral("versions")));
    if (!dir.startsWith(versionsRoot + QLatin1Char('/'))
        || dir.mid(versionsRoot.size() + 1).contains(QLatin1Char('/'))) {
        return fail(QStringLiteral("只能采用当前游戏目录 versions 下已安装的版本目录：%1").arg(dir));
    }
    const QList<Profile> profiles = scanProfiles(gameRoot);
    const Profile *profile = findProfileByDirectory(profiles, dir);
    if (!profile) return fail(QStringLiteral("所选版本目录无法读取为可用的游戏版本：%1").arg(dir));
    const bool sameGameVersion = profile->baseId == plan.minecraft;
    if (QDir::cleanPath(QFileInfo(plan.versionDirectory).absoluteFilePath()) == dir) {
        return succeed(QStringLiteral("实例已在使用该版本：%1。").arg(profileTitle(*profile)));
    }
    if (profile->bootstrap && components::hasCoreChange(plan)) return fail(bootstrapCoreMessage());
    const OptiFineCatalog *catalog = installer && installer->optiFineCatalog().loaded
        ? &installer->optiFineCatalog() : nullptr;
    components::Plan next = plan;
    next.versionDirectory = profile->directory;
    next.minecraft = profile->baseId;
    if (!profile->loader.isEmpty()) {
        next.loader = profile->loader;
        next.loaderVersion = profile->loaderVersion;
        next.disabledLoader.clear();
        next.disabledLoaderVersion.clear();
    } else {
        if (sameGameVersion && canonicalLoader(plan.loader) != QStringLiteral("none")) {
            next.disabledLoader = plan.loader;
            next.disabledLoaderVersion = plan.loaderVersion;
        }
        next.loader = QStringLiteral("none");
        next.loaderVersion.clear();
    }
    if (!profile->optiFine.isEmpty()) {
        next.optiFine = profile->optiFine;
        next.disabledOptiFine.clear();
        next.optiFineMod.clear();
        next.optiFineHash.clear();
    } else if (!plan.optiFine.isEmpty()) {
        bool keepCombo = false;
        if (sameGameVersion && !profile->loader.isEmpty()
            && (profile->loader == QStringLiteral("forge") || profile->loader == QStringLiteral("neoforge"))) {
            const bool hasCachedMod = !plan.optiFineMod.isEmpty() && safeFileName(plan.optiFineMod)
                && !plan.optiFineHash.isEmpty()
                && QFileInfo(components::artifactPath(instance.directory, plan.optiFineHash)).isFile();
            const auto of = optiFineBuild(plan.minecraft, plan.optiFine, plan.optiFine.contains(QStringLiteral("_pre")));
            keepCombo = hasCachedMod && evaluateOptiFineCombination(plan.minecraft, profile->loader,
                                                                    profile->loaderVersion, of, catalog).installable();
        }
        if (!keepCombo) {
            if (sameGameVersion) {
                next.disabledOptiFine = plan.optiFine;
                next.optiFine.clear();
            } else {
                next.disabledOptiFine.clear();
                next.optiFine.clear();
                next.optiFineMod.clear();
                next.optiFineHash.clear();
            }
        }
    } else if (!sameGameVersion) {
        // 目标 profile 没有 OptiFine，且换了游戏版本：旧版本的禁用槽与受管模组不沿用。
        next.disabledOptiFine.clear();
        next.optiFineMod.clear();
        next.optiFineHash.clear();
    }
    if (!sameGameVersion) {
        // 不同游戏版本的原生 LWJGL 代际不保证相同：不沿用旧版本的 LWJGL 覆盖与禁用槽。
        next.lwjgl.clear();
        next.disabledLoader.clear();
        next.disabledLoaderVersion.clear();
        next.disabledOptiFine.clear();
        if (!next.optiFine.isEmpty() && next.loader == QStringLiteral("none")) {
            next.optiFineMod.clear();
            next.optiFineHash.clear();
        }
    }
    QString done = QStringLiteral("已采用本机已安装版本：%1；不下载、不新建实例。").arg(profileTitle(*profile));
    if (!sameGameVersion) {
        done += QStringLiteral("（更换了游戏版本：旧版本的 LWJGL 覆盖与禁用槽不沿用；补丁与替换 JAR 保留，可回滚撤销。）");
    }
    return applyPlan(id, next, done);
}
