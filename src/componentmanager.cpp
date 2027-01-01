#include "componentmanager_p.h"
#include "i18n.h"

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
    return componentText("components.loader.vanilla");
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
StateText coreArtifactProblem(const QString &instanceDir, const QString &hash, const QString &label)
{
    const QString artifact = components::artifactPath(instanceDir, hash);
    if (artifact.size() == 0)
        return componentText("components.artifact.invalid_hash").arg(label);
    const QStringList managedParts{QStringLiteral(".launcher"),
                                   QStringLiteral(".launcher/components"),
                                   QStringLiteral(".launcher/components/blobs")};
    for (const QString &part : managedParts) {
        if (QFileInfo(QDir(instanceDir).filePath(part)).isSymLink())
            return componentText("components.artifact.managed_path_symlink").arg(label);
    }
    const QFileInfo info(artifact);
    if (info.isSymLink())
        return componentText("components.artifact.managed_file_symlink").arg(label);
    if (!info.isFile())
        return componentText("components.artifact.managed_file_missing").arg(label);
    const QString actual = sha256HexOfFile(artifact);
    if (actual.size() == 0)
        return componentText("components.artifact.managed_file_unreadable").arg(label);
    if (actual != hash)
        return componentText("components.artifact.managed_file_corrupted").arg(label);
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
    const QString bootHint = componentText("components.bootstrap.row_hint");

    // 基础 Minecraft：禁用与删除不可用。
    rows << makeRow(QStringLiteral("minecraft"), QStringLiteral("Minecraft"),
                    plan.minecraft.isEmpty() ? componentText("components.common.unknown") : plan.minecraft, true,
                    false, false, false, false, true,
                    componentText("components.row.minecraft.detail"));

    // 必要 LWJGL：禁用与删除不可用；可切到同代兼容版本或跟随版本。
    const QString nativeLwjgl = components::lwjglVersion(versionData);
    const bool lwjglSpecified = !plan.lwjgl.isEmpty();
    const QString lwjglShown = lwjglSpecified ? plan.lwjgl
        : (nativeLwjgl.isEmpty() ? componentText("components.common.unknown") : nativeLwjgl);
    const QString lwjglDetail = lwjglSpecified
        ? componentText("components.row.lwjgl.detail_specified").arg(plan.lwjgl)
        : componentText("components.row.lwjgl.detail_follow_default")
              .arg(nativeLwjgl.isEmpty() ? QString() : componentText("components.row.lwjgl.default_version_hint").arg(nativeLwjgl));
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
    QString loaderVersion = componentText("components.row.not_installed");
    QString shownLoaderLabel = loaderDisplayName(shownLoader);
    if (loaderPresent) {
        loaderVersion = loaderDisplayName(shownLoader);
        if (!shownLoaderVersion.isEmpty()) {
            shownLoaderLabel += QLatin1Char(' ') + shownLoaderVersion;
            loaderVersion += QLatin1Char(' ') + shownLoaderVersion;
        }
        if (loaderDisabled) loaderVersion += componentText("components.common.disabled_suffix");
    }
    QString loaderDetail;
    if (loaderActive) {
        loaderDetail = componentText("components.row.loader.detail_enabled");
    } else if (loaderDisabled) {
        loaderDetail = componentText("components.row.loader.detail_disabled").arg(shownLoaderLabel);
    } else {
        loaderDetail = componentText("components.row.loader.detail_absent");
    }
    rows << makeRow(QStringLiteral("loader"), componentText("components.row.loader.name"), loaderVersion,
                    loaderActive, loaderPresent, false, false, loaderPresent, true, loaderDetail);

    // OptiFine：启用/禁用/移除可用；独立或组合模式由加载器与受管模组决定。
    const bool optiFineActive = !plan.optiFine.isEmpty();
    const bool optiFineDisabled = !optiFineActive && !plan.disabledOptiFine.isEmpty();
    const bool optiFinePresent = optiFineActive || optiFineDisabled;
    const QString shownOptiFine = optiFineActive ? plan.optiFine : plan.disabledOptiFine;
    QString optiFineVersion = componentText("components.row.not_installed");
    if (optiFinePresent) {
        optiFineVersion = shownOptiFine;
        if (optiFineDisabled) optiFineVersion += componentText("components.common.disabled_suffix");
    }
    QString optiFineDetail;
    if (optiFineActive && loaderActive && (activeLoader == QStringLiteral("forge") || activeLoader == QStringLiteral("neoforge"))) {
        optiFineDetail = componentText("components.row.optifine.detail_enabled_combo")
                             .arg(loaderDisplayName(activeLoader));
    } else if (optiFineActive) {
        optiFineDetail = componentText("components.row.optifine.detail_enabled_standalone");
    } else if (optiFineDisabled) {
        optiFineDetail = componentText("components.row.optifine.detail_disabled").arg(shownOptiFine);
    } else {
        optiFineDetail = componentText("components.row.optifine.detail_absent");
    }
    rows << makeRow(QStringLiteral("optifine"), QStringLiteral("OptiFine"), optiFineVersion,
                    optiFineActive, optiFinePresent, false, false, optiFinePresent, true, optiFineDetail);

    // 替换客户端 JAR：可切换、禁用、移除；Forge/NeoForge 的 BootstrapLauncher 下不能生效。
    const bool replacementSet = !plan.replacement.isEmpty();
    QString replacementVersion = componentText("components.row.not_configured");
    if (replacementSet) {
        replacementVersion = !plan.replacementName.isEmpty()
            ? plan.replacementName : QStringLiteral("SHA256 ") + shortHash(plan.replacement);
        if (!plan.replacementEnabled) replacementVersion += componentText("components.common.disabled_suffix");
    }
    const QString replacementDetail = bootstrap
        ? componentText("components.row.replacement.detail_bootstrap").arg(bootHint)
        : (replacementSet
               ? componentText("components.row.replacement.detail_set").arg(shortHash(plan.replacement))
               : componentText("components.row.replacement.detail_absent"));
    rows << makeRow(QStringLiteral("replacement"), componentText("components.row.replacement.name"),
                    replacementVersion, replacementSet && plan.replacementEnabled, replacementSet && !(bootstrap && !plan.replacementEnabled),
                    false, false, replacementSet, !bootstrap, replacementDetail);

    // 补丁：顺序即覆盖顺序，后者优先；支持上下移与禁用/移除。
    for (int index = 0; index < plan.patches.size(); ++index) {
        const auto &patch = plan.patches.at(index);
        const bool usable = !patch.hash.isEmpty();
        const QString name = patch.name.isEmpty()
            ? componentText("components.patch.label").arg(index + 1) : patch.name;
        const QString version = usable ? QStringLiteral("SHA256 ") + shortHash(patch.hash)
                                       : componentText("components.patch.invalid");
        const QString detail = bootstrap
            ? componentText("components.row.patch.detail_bootstrap").arg(bootHint)
            : componentText("components.row.patch.detail").arg(index + 1);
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
    // 语言热切换：只重译已保存状态并发出只读通知；不重跑安装、不重置选择、不改变实例归属。
    if (I18n *context = I18n::instance())
        connect(context, &I18n::languageChanged, this, &ComponentManager::retranslate);
}

ComponentManager::~ComponentManager() = default;

void ComponentManager::retranslate()
{
    // getter 按当前语言渲染；仅在渲染值确实可能变化时发出对应属性通知（空值不发，
    // 避免面板把空错误/空候选取作“重置选项”的时机）。归属信号不发出，归属保持不变。
    // 不发 changed()/cancelled()/busyChanged()：语言切换不是业务终态，不触发实例刷新、
    // 不重跑安装、不重选实例；retranslated() 只让面板重取 info() 中已渲染的行与标题。
    if (!d->error.isEmpty()) emit errorChanged();
    if (!d->status.isEmpty()) emit statusChanged();
    if (!d->conflictReason.isEmpty()) emit conflictReasonChanged();
    if (!d->alternativeOps.isEmpty()) emit alternativesChanged();
    emit retranslated();
}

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
QString ComponentManager::error() const { return d->error.render(); }
QVariantMap ComponentManager::errorMessage() const { return d->snapshot(d->error, d->errorToken); }
QString ComponentManager::messageText(qint64 token) const
{
    const auto found = d->retainedMessages.constFind(token);
    return found == d->retainedMessages.constEnd() ? QString() : found->render();
}
QString ComponentManager::errorOwnerId() const { return d->errorOwnerId; }
QString ComponentManager::status() const { return d->status.render(); }
QVariantMap ComponentManager::statusMessage() const { return d->snapshot(d->status, d->statusToken); }
QString ComponentManager::statusOwnerId() const { return d->statusOwnerId; }
QVariantList ComponentManager::alternatives() const
{
    QVariantList list;
    list.reserve(d->alternativeOps.size());
    for (const auto &op : d->alternativeOps) {
        QVariantMap item;
        item.insert(QStringLiteral("title"), op.title.render());
        item.insert(QStringLiteral("description"), op.description.render());
        list << item;
    }
    return list;
}
QString ComponentManager::alternativesOwnerId() const { return d->alternativesOwnerId; }
QString ComponentManager::conflictOwnerId() const { return d->conflictOwnerId; }
QString ComponentManager::conflictReason() const { return d->conflictReason.render(); }
QVariantMap ComponentManager::conflictReasonMessage() const
{
    return d->snapshot(d->conflictReason, d->conflictToken);
}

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

qint64 ComponentManager::Private::retainMessage(const StateText &value)
{
    if (value.isEmpty()) return 0;
    const qint64 token = nextMessageToken++;
    retainedMessages.insert(token, value);
    while (retainedMessages.size() > 128) retainedMessages.erase(retainedMessages.begin());
    return token;
}

QVariantMap ComponentManager::Private::snapshot(const StateText &value, qint64 token) const
{
    if (token == 0 || value.isEmpty()) return {};
    return {{QStringLiteral("token"), token}, {QStringLiteral("text"), value.render()}};
}

bool ComponentManager::Private::sameAlternatives(const QList<Alternative> &a, const QList<Alternative> &b)
{
    if (a.size() != b.size()) return false;
    for (int i = 0; i < a.size(); ++i) {
        if (a.at(i).identity != b.at(i).identity || a.at(i).keepCurrent != b.at(i).keepCurrent)
            return false;
    }
    return true;
}

void ComponentManager::Private::setError(const StateText &value)
{
    // 空值只清除当前实例（或无人持有）的错误；其他实例的错误与归属保留，避免 B 的操作抹掉 A 的冲突说明。
    if (value.isEmpty()) {
        if (!error.isEmpty() && !currentActorId.isEmpty() && !errorOwnerId.isEmpty()
            && errorOwnerId != currentActorId)
            return;
        if (error.isEmpty() && errorOwnerId.isEmpty()) return;
        error = StateText();
        errorToken = 0;
        errorOwnerId.clear();
        q->errorChanged();
        q->errorOwnerIdChanged();
        return;
    }
    const QString owner = currentActorId;
    if (errorOwnerId == owner && error.render() == value.render()) {
        error = value;
        errorToken = retainMessage(value);
        return;
    }
    error = value;
    errorToken = retainMessage(value);
    errorOwnerId = owner;
    q->errorChanged();
    q->errorOwnerIdChanged();
}

void ComponentManager::Private::setStatus(const StateText &value)
{
    // 状态同属发起实例；空状态不覆盖其他实例保留的冲突说明。
    if (value.isEmpty()) {
        if (!status.isEmpty() && !currentActorId.isEmpty() && !statusOwnerId.isEmpty()
            && statusOwnerId != currentActorId)
            return;
        if (status.isEmpty() && statusOwnerId.isEmpty()) return;
        status = StateText();
        statusToken = 0;
        statusOwnerId.clear();
        q->statusChanged();
        q->statusOwnerIdChanged();
        return;
    }
    const QString owner = currentActorId;
    if (statusOwnerId == owner && status.render() == value.render()) {
        status = value;
        statusToken = retainMessage(value);
        return;
    }
    status = value;
    statusToken = retainMessage(value);
    statusOwnerId = owner;
    q->statusChanged();
    q->statusOwnerIdChanged();
}

void ComponentManager::Private::setAlternatives(const QList<Alternative> &ops)
{
    const QString owner = ops.isEmpty() ? QString()
        : (!conflictOwnerId.isEmpty() ? conflictOwnerId : currentActorId);
    if (sameAlternatives(alternativeOps, ops) && alternativesOwnerId == owner && !ops.isEmpty()) return;
    alternativeOps = ops;
    const bool ownerChanged = alternativesOwnerId != owner;
    alternativesOwnerId = owner;
    if (ownerChanged) q->alternativesOwnerIdChanged();
    q->alternativesChanged();
}

bool ComponentManager::Private::isConflictOwner(const QString &id) const
{
    return !id.isEmpty() && conflictOwnerId == id;
}

void ComponentManager::Private::applyConflictState(const QString &id, const Selection &pending,
                                                    const StateText &reason,
                                                    const QList<Alternative> &candidates,
                                                    bool pendingForOffer)
{
    const bool ownerChanged = conflictOwnerId != id;
    const bool reasonChanged = conflictReason.render() != reason.render();
    conflictPending = pending;
    conflictReason = reason;
    conflictToken = retainMessage(reason);
    hasConflictPending = pendingForOffer;
    conflictOwnerId = id;
    if (ownerChanged) q->conflictOwnerIdChanged();
    if (reasonChanged) q->conflictReasonChanged();
    if (candidates.isEmpty()) {
        if (!alternativeOps.isEmpty() || !alternativesOwnerId.isEmpty()) {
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
                                               const StateText &reason,
                                               const QList<Alternative> &candidates)
{
    applyConflictState(id, pending, reason, candidates, true);
}

void ComponentManager::Private::setSessionConflictFor(const QString &id, const Selection &pending,
                                                      const StateText &reason,
                                                      const QList<Alternative> &candidates)
{
    // 会话内冲突：候选属于本会话实例，但 hasConflictPending 保持 false，
    // offerAlternatives 仍按安装器当前选择重算（玩家调整选择后候选应对应新选择）；同时保留冲突说明。
    setError(reason);
    applyConflictState(id, pending, reason, candidates, false);
}

bool ComponentManager::Private::reportConflict(const QString &id, const Selection &pending,
                                               const StateText &reason,
                                               const QList<Alternative> &candidates)
{
    setError(reason);
    auto withReason = [&reason](const char *key) {
        return StateText::dynamicText([key = QString::fromLatin1(key), reason] {
            return i18n::message(key, {reason.render()}).render();
        });
    };
    // 已有其他实例的待处理冲突时，不抢占/清除它的候选与冲突说明；本次只报告自己的失败原因。
    if (!conflictOwnerId.isEmpty() && conflictOwnerId != id) {
        setStatus(withReason(candidates.isEmpty() ? "components.conflict.retained"
                                                  : "components.conflict.foreign_pending"));
        return false;
    }
    setConflictFor(id, pending, reason, candidates);
    setStatus(withReason(candidates.isEmpty() ? "components.conflict.retained"
                                              : "components.conflict.choose_or_keep"));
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
        conflictReason = StateText();
        conflictToken = 0;
        conflictOwnerId.clear();
        conflictChanged = true;
    }
    if (conflictChanged) {
        q->conflictOwnerIdChanged();
        q->conflictReasonChanged();
    }
    if (!ownsAlternatives) return;
    const bool hadAlternatives = !alternativeOps.isEmpty() || !alternativesOwnerId.isEmpty();
    if (!hadAlternatives) return;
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
                                             components::Plan *plan, StateText *errorOut) const
{
    InstanceStore *s = storePtr();
    s->load();
    const auto found = s->instance(id);
    if (!found.isValid()) {
        if (errorOut) *errorOut = componentText("components.error.instance_not_found");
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
    return fail(StateText::raw(text));
}

bool ComponentManager::Private::fail(const StateText &message)
{
    setError(message);
    setStatus(message);
    return false;
}

bool ComponentManager::Private::succeed(const StateText &message)
{
    setError(StateText());
    setStatus(message);
    return true;
}

bool ComponentManager::Private::applyPlan(const QString &id, const components::Plan &next,
                                          const StateText &successStatus, bool *written)
{
    if (written) *written = false;
    QString storeError;
    if (!storePtr()->applyComponents(id, next, &storeError)) {
        return fail(storeError.isEmpty()
            ? StateText(i18n::message("components.error.save_components_failed",
                                      {i18n::message("components.error.save_index_failed").render()}))
            : StateText::dynamicText([storeError] {
                  return i18n::message("components.error.save_components_failed",
                                       {storeError}).render();
              }));
    }
    if (written) *written = true;
    setError(StateText());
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
    if (d->busy) return d->fail(componentText("components.error.busy_modify"));
    if (!d->guardAllows(id)) return false;
    if (d->session.active && !d->session.id.isEmpty() && d->session.id != id)
        return d->fail(componentText("components.error.other_session_busy"));
    if (operation == QStringLiteral("toggle")) return d->toggle(id, key);
    if (operation == QStringLiteral("remove")) return d->remove(id, key);
    if (operation == QStringLiteral("up") || operation == QStringLiteral("down")) {
        int index = -1;
        if (!parsePatchKey(key, &index)) return d->fail(componentText("components.error.patch_move_only"));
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
    return d->fail(componentText("components.error.unsupported_action").arg(op));
}

bool ComponentManager::Private::reload(const QString &id)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    if (busy) {
        q->changed(id);
        return true;
    }
    clearConflictFor(id);
    succeed(componentText("components.status.reloaded"));
    q->changed(id);
    return true;
}

bool ComponentManager::Private::openDirectory(const QString &id, bool libraries)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString gameRoot = gameRootFor(instance, plan);
    const QString target = libraries
        ? (gameRoot.isEmpty() ? QString() : QDir(gameRoot).filePath(QStringLiteral("libraries")))
        : instance.directory;
    if (target.isEmpty() || !QFileInfo(target).isDir()) {
        return fail(libraries ? componentText("components.error.libraries_dir_missing").arg(target)
                               : componentText("components.error.instance_dir_missing").arg(target));
    }
    const QUrl url = QUrl::fromLocalFile(target);
    const bool opened = hasOpenUrl ? openUrl(url) : QDesktopServices::openUrl(url);
    if (!opened) return fail(componentText("components.error.open_dir_failed").arg(QDir::toNativeSeparators(target)));
    return succeed(libraries ? componentText("components.status.opened_libraries") : componentText("components.status.opened_instance_dir"));
}

bool ComponentManager::Private::rollback(const QString &id)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    if (!instance.hasPreviousComponents) return fail(componentText("components.error.no_rollback"));
    QString storeError;
    if (!storePtr()->rollbackComponents(id, &storeError)) {
        const auto detail = !storeError.isEmpty() ? storeError : componentText("components.error.restore_previous_failed");
        return fail(componentText("components.error.rollback_failed").arg(detail));
    }
    succeed(componentText("components.status.rollback_done"));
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
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString rowKey = key.trimmed();
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    clearConflictFor(id);

    if (rowKey == QStringLiteral("minecraft"))
        return fail(componentText("components.error.minecraft_required"));
    if (rowKey == QStringLiteral("lwjgl"))
        return fail(componentText("components.error.lwjgl_required_toggle"));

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
                return fail(componentText("components.error.vanilla_dir_missing_disable_loader").arg(plan.minecraft));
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
            StateText targetText;
            if (optiFineActive && next.optiFine.isEmpty()) {
                targetText = componentText("components.status.loader_disabled_with_optifine")
                                 .arg(loaderDisplayName(activeLoader), plan.optiFine, plan.minecraft);
            } else {
                const StateText target = next.optiFine.isEmpty()
                    ? StateText::dynamicText([optiFine = next.optiFine] {
                          return i18n::message("components.common.standalone_optifine", {optiFine}).render();
                      })
                    : StateText::raw(QStringLiteral("Minecraft ") + plan.minecraft);
                const QString loaderName = loaderDisplayName(activeLoader);
                const QString loaderVersion = plan.loaderVersion;
                targetText = StateText::dynamicText([loaderName, loaderVersion, target] {
                    return i18n::message("components.status.loader_disabled",
                                         {loaderName, loaderVersion, target.render()}).render();
                });
            }
            return applyPlan(id, next, targetText);
        }
        // 启用：从禁用槽恢复；需要已安装的同版本加载器 profile，组合 OptiFine 还需要受管模组缓存。
        const QString disabledLoader = canonicalLoader(plan.disabledLoader);
        if (disabledLoader == QStringLiteral("none")) {
            return fail(componentText("components.error.no_loader_to_restore"));
        }
        const QString disabledVersion = normalizeLoaderVersion(disabledLoader, plan.minecraft, plan.disabledLoaderVersion);
        const Profile *loaderProfile = findLoaderProfile(profiles, plan.minecraft, disabledLoader, disabledVersion);
        if (!loaderProfile) {
            return fail(componentText("components.error.loader_dir_not_installed")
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
                                 componentText("components.status.loader_enabled_with_optifine")
                                     .arg(loaderVersionText(disabledLoader, disabledVersion), plan.optiFine));
            }
            // 冲突或需要安装组合模组：说明原因，提供兼容候选，保留现状。
            Selection pending{plan.minecraft, disabledLoader, disabledVersion, plan.optiFine};
            StateText reason;
            if (!comboLoader) {
                reason = StateText::raw(!compat.reason.isEmpty() ? compat.reason : compat.summary);
                if (reason.isEmpty())
                    reason = componentText("components.error.optifine_loader_no_compat").arg(plan.optiFine, loaderDisplayName(disabledLoader));
            } else if (!compat.installable()) {
                reason = componentText("components.status.loader_not_enabled_reason")
                    .arg(!compat.reason.isEmpty() ? compat.reason : compat.summary,
                         loaderDisplayName(disabledLoader));
            } else {
                reason = componentText("components.error.loader_optifine_combo_not_cached")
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
        return applyPlan(id, next, componentText("components.status.loader_enabled").arg(loaderVersionText(disabledLoader, disabledVersion)));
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
                    return fail(componentText("components.error.vanilla_dir_missing_disable_optifine").arg(plan.minecraft));
                }
                next.versionDirectory = baseDir;
                next.optiFineMod.clear();
                next.optiFineHash.clear();
            } else {
                const Profile *loaderProfile = findLoaderProfile(profiles, plan.minecraft, loader, plan.loaderVersion);
                if (loaderProfile) next.versionDirectory = loaderProfile->directory;
            }
            return applyPlan(id, next, componentText("components.status.optifine_disabled")
                                             .arg(plan.optiFine,
                                                  loaderActive ? loaderVersionText(loader, plan.loaderVersion)
                                                               : QStringLiteral("Minecraft ") + plan.minecraft));
        }
        // 启用：从禁用槽恢复。
        const QString build = plan.disabledOptiFine;
        if (build.isEmpty()) {
            return fail(componentText("components.error.no_optifine_to_restore"));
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
                return applyPlan(id, next, componentText("components.status.optifine_enabled_combo")
                                                 .arg(build, loaderDisplayName(loader)));
            }
            Selection pending{plan.minecraft, loader, plan.loaderVersion, build};
            StateText reason;
            if (!comboLoader) {
                reason = StateText::raw(!compat.reason.isEmpty() ? compat.reason : compat.summary);
                if (reason.isEmpty())
                    reason = componentText("components.error.optifine_loader_no_compat").arg(build, loaderDisplayName(loader));
            } else if (!compat.installable()) {
                reason = componentText("components.status.optifine_not_enabled_reason")
                    .arg(!compat.reason.isEmpty() ? compat.reason : compat.summary, build);
            } else {
                reason = componentText("components.error.optifine_combo_not_cached")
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
            const StateText reason = componentText("components.error.standalone_optifine_not_installed").arg(build);
            return reportConflict(id, pending, reason, candidates);
        }
        components::Plan next = plan;
        next.optiFine = build;
        next.disabledOptiFine.clear();
        next.versionDirectory = standalone->directory;
        next.optiFineMod.clear();
        next.optiFineHash.clear();
        return applyPlan(id, next, componentText("components.status.standalone_optifine_enabled")
                                         .arg(build, standalone->id));
    }

    // ---- 替换客户端 JAR ----
    if (rowKey == QStringLiteral("replacement")) {
        if (plan.replacement.isEmpty()) return fail(componentText("components.error.no_replacement"));
        if (plan.replacementEnabled) {
            components::Plan next = plan;
            next.replacementEnabled = false;
            return applyPlan(id, next, componentText("components.status.replacement_disabled"));
        }
        if (effectiveBootstrap(plan, profiles)) return fail(componentText("components.replacement.bootstrap_blocked_toggle"));
        const QString replacementLabel = componentText("components.replacement.label")
            .arg(plan.replacementName.size() > 0 ? plan.replacementName : shortHash(plan.replacement));
        const StateText replacementProblem =
            coreArtifactProblem(instance.directory, plan.replacement, replacementLabel);
        if (!replacementProblem.isEmpty()) return fail(replacementProblem);
        components::Plan next = plan;
        next.replacementEnabled = true;
        return applyPlan(id, next, componentText("components.status.replacement_enabled")
                                         .arg(!plan.replacementName.isEmpty() ? plan.replacementName : plan.replacement));
    }

    // ---- 补丁 ----
    int patchIndex = -1;
    if (parsePatchKey(rowKey, &patchIndex)) {
        if (patchIndex < 0 || patchIndex >= plan.patches.size()) return fail(componentText("components.error.patch_not_found").arg(rowKey));
        const auto &patch = plan.patches.at(patchIndex);
        if (patch.hash.isEmpty()) return fail(componentText("components.error.patch_missing_content"));
        if (patch.enabled) {
            components::Plan next = plan;
            next.patches[patchIndex].enabled = false;
            return applyPlan(id, next, componentText("components.status.patch_disabled").arg(patch.name));
        }
        if (effectiveBootstrap(plan, profiles)) return fail(componentText("components.patch.bootstrap_blocked_toggle"));
        const QString patchLabel = componentText("components.patch.label")
            .arg(patch.name.size() > 0 ? patch.name : shortHash(patch.hash));
        const StateText patchProblem = coreArtifactProblem(instance.directory, patch.hash, patchLabel);
        if (!patchProblem.isEmpty()) return fail(patchProblem);
        components::Plan next = plan;
        next.patches[patchIndex].enabled = true;
        return applyPlan(id, next, componentText("components.status.patch_enabled").arg(patch.name));
    }

    return fail(componentText("components.error.unknown_row").arg(key));
}

bool ComponentManager::Private::remove(const QString &id, const QString &key)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString rowKey = key.trimmed();
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    clearConflictFor(id);

    if (rowKey == QStringLiteral("minecraft"))
        return fail(componentText("components.error.minecraft_required"));
    if (rowKey == QStringLiteral("lwjgl"))
        return fail(componentText("components.error.lwjgl_required_remove"));

    if (rowKey == QStringLiteral("loader")) {
        const QString loader = canonicalLoader(plan.loader);
        if (loader == QStringLiteral("none")) return fail(componentText("components.error.no_loader_to_remove"));
        const QString baseDir = baseDirectoryFor(plan, profiles, gameRoot);
        if (baseDir.isEmpty() || !QFileInfo(baseDir).isDir()) {
            return fail(componentText("components.error.vanilla_dir_missing_remove_loader").arg(plan.minecraft));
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
                             ? componentText("components.status.loader_removed_with_optifine")
                                   .arg(loaderDisplayName(loader), plan.minecraft)
                             : componentText("components.status.loader_removed")
                                   .arg(loaderDisplayName(loader),
                                        !next.optiFine.isEmpty()
                                            ? componentText("components.common.standalone_optifine").arg(next.optiFine)
                                            : QStringLiteral("Minecraft ") + plan.minecraft));
    }

    if (rowKey == QStringLiteral("optifine")) {
        const bool anything = !plan.optiFine.isEmpty() || !plan.disabledOptiFine.isEmpty()
            || !plan.optiFineMod.isEmpty() || !plan.optiFineHash.isEmpty();
        if (!anything) return fail(componentText("components.error.no_optifine_to_remove"));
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
                return fail(componentText("components.error.vanilla_dir_missing_remove_optifine").arg(plan.minecraft));
            }
            next.versionDirectory = baseDir;
        }
        return applyPlan(id, next,
                         !build.isEmpty() ? componentText("components.status.optifine_removed_cached")
                                                       : componentText("components.status.optifine_removed"));
    }

    if (rowKey == QStringLiteral("replacement")) {
        if (plan.replacement.isEmpty()) return fail(componentText("components.error.no_replacement_to_remove"));
        components::Plan next = plan;
        next.replacement.clear();
        next.replacementName.clear();
        next.replacementEnabled = true;
        return applyPlan(id, next, componentText("components.status.replacement_removed"));
    }

    int patchIndex = -1;
    if (parsePatchKey(rowKey, &patchIndex)) {
        if (patchIndex < 0 || patchIndex >= plan.patches.size()) return fail(componentText("components.error.patch_not_found").arg(rowKey));
        components::Plan next = plan;
        const QString name = next.patches.at(patchIndex).name.isEmpty()
            ? componentText("components.patch.label").arg(patchIndex + 1) : next.patches.at(patchIndex).name;
        next.patches.removeAt(patchIndex);
        return applyPlan(id, next, componentText("components.status.patch_removed").arg(name));
    }

    return fail(componentText("components.error.unknown_row").arg(key));
}

bool ComponentManager::Private::movePatch(const QString &id, int index, bool up)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    if (index < 0 || index >= plan.patches.size()) return fail(componentText("components.error.patch_not_found").arg(QStringLiteral("patch:%1").arg(index)));
    if (up && index == 0) return fail(componentText("components.error.patch_already_first"));
    if (!up && index + 1 >= plan.patches.size()) return fail(componentText("components.error.patch_already_last"));
    components::Plan next = plan;
    next.patches.swapItemsAt(index, up ? index - 1 : index + 1);
    return applyPlan(id, next, componentText("components.status.patch_moved")
                                     .arg(index + 1).arg(up ? index : index + 2));
}

bool ComponentManager::Private::addPatch(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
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
            return fail(componentText("components.error.only_local_file_unsupported_url").arg(rawValue));
    }
    const QString path = pathFromValue(value);
    if (path.size() == 0) return fail(componentText("components.error.choose_patch_jar"));
    const QFileInfo file(path);
    if (file.isSymLink())
        return fail(componentText("components.error.only_local_file_no_symlink").arg(path));
    if (!file.isFile()) return fail(componentText("components.error.patch_file_missing").arg(path));
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    if (effectiveBootstrap(plan, profiles)) return fail(componentText("components.patch.bootstrap_blocked_add"));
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
        ? componentText("components.patch.label").arg(plan.patches.at(existingIndex).name.size() > 0
                                            ? plan.patches.at(existingIndex).name
                                            : shortHash(sourceHash))
        : QString();
    const bool existingBroken = existingIndex >= 0
        && !coreArtifactProblem(instance.directory, sourceHash, existingLabel).isEmpty();
    // 受管缓存的安全校验与恢复（含 blob 自身是符号链接时只移除链接入口再写回普通
    // 文件）集中在 importArtifact；这里不删除任何文件，也不跟随链接。
    QString hash;
    QString importError;
    if (!components::importArtifact(instance.directory, file.absoluteFilePath(), &hash, &importError)) {
        return fail(!importError.isEmpty()
                        ? componentText("components.error.patch_import_failed").arg(importError)
                        : componentText("components.error.patch_import_invalid_archive"));
    }
    if (existingIndex >= 0) {
        // 缓存原本正常：按原规则拒绝重复添加。
        if (!existingBroken) return fail(componentText("components.error.patch_duplicate").arg(file.fileName()));
        // 缓存原本缺失/损坏/是符号链接：导入已补回，核对后报告恢复，不改启用状态与历史。
        const StateText restoreProblem = coreArtifactProblem(instance.directory, hash, existingLabel);
        if (!restoreProblem.isEmpty()) return fail(restoreProblem);
        return succeed(componentText("components.status.patch_cache_restored")
                           .arg(existingLabel, shortHash(hash)));
    }
    components::Patch patch;
    patch.hash = hash;
    patch.name = file.fileName().isEmpty() ? i18n::source("components.patch.default_file_name") : file.fileName();
    patch.enabled = true;
    components::Plan next = plan;
    next.patches.append(patch);
    return applyPlan(id, next, componentText("components.status.patch_added")
                                     .arg(patch.name, shortHash(hash)));
}

bool ComponentManager::Private::replaceClient(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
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
            return fail(componentText("components.error.only_local_file_unsupported_url").arg(rawValue));
    }
    const QString path = pathFromValue(value);
    if (path.size() == 0) return fail(componentText("components.error.choose_replacement_jar"));
    const QFileInfo file(path);
    if (file.isSymLink())
        return fail(componentText("components.error.only_local_file_no_symlink").arg(path));
    if (!file.isFile()) return fail(componentText("components.error.replacement_file_missing").arg(path));
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    if (effectiveBootstrap(plan, profiles)) return fail(componentText("components.replacement.bootstrap_blocked_set"));
    QString hash;
    QString importError;
    if (!components::importArtifact(instance.directory, file.absoluteFilePath(), &hash, &importError)) {
        return fail(!importError.isEmpty()
                        ? componentText("components.error.replacement_import_failed").arg(importError)
                        : componentText("components.error.replacement_import_invalid_archive"));
    }
    components::Plan next = plan;
    next.replacement = hash;
    next.replacementName = file.fileName().isEmpty() ? i18n::source("components.replacement.default_file_name") : file.fileName();
    next.replacementEnabled = true;
    if (next == plan) return succeed(componentText("components.status.replacement_unchanged"));
    return applyPlan(id, next, componentText("components.status.replacement_set")
                                     .arg(next.replacementName, shortHash(hash)));
}

bool ComponentManager::Private::changeLwjgl(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    const QString gameRoot = gameRootFor(instance, plan);
    const QJsonObject versionData = mergedVersionData(plan, gameRoot);
    const QStringList choices = versionData.isEmpty() || gameRoot.isEmpty()
        ? QStringList() : components::lwjglChoices(gameRoot, versionData);
    const QString wanted = value.trimmed();
    if (wanted.isEmpty()) {
        if (plan.lwjgl.isEmpty()) return succeed(componentText("components.status.lwjgl_already_default"));
        components::Plan next = plan;
        next.lwjgl.clear();
        return applyPlan(id, next, componentText("components.status.lwjgl_follow_default"));
    }
    if (wanted == plan.lwjgl) return succeed(componentText("components.status.lwjgl_already_version").arg(wanted));
    if (!choices.contains(wanted)) {
        return fail(componentText("components.error.lwjgl_invalid_choice")
                        .arg(wanted, choices.isEmpty() ? componentText("components.common.no_lwjgl_candidates")
                                                              : choices.join(componentText("components.common.list_separator"))));
    }
    components::Plan next = plan;
    next.lwjgl = wanted;
    return applyPlan(id, next, componentText("components.status.lwjgl_switched").arg(wanted));
}

bool ComponentManager::Private::adoptLocalVersion(const QString &id, const QString &value)
{
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    clearConflictFor(id);
    const QString raw = pathFromValue(value);
    if (raw.isEmpty()) return fail(componentText("components.error.choose_local_version_dir"));
    const QString gameRoot = gameRootFor(instance, plan);
    if (gameRoot.isEmpty()) return fail(componentText("components.error.game_dir_unknown"));
    QFileInfo dirInfo(raw);
    if (!dirInfo.isDir()) return fail(componentText("components.error.local_version_dir_missing").arg(raw));
    const QString dir = QDir::cleanPath(dirInfo.absoluteFilePath());
    const QString versionsRoot = QDir::cleanPath(QDir(gameRoot).filePath(QStringLiteral("versions")));
    if (!dir.startsWith(versionsRoot + QLatin1Char('/'))
        || dir.mid(versionsRoot.size() + 1).contains(QLatin1Char('/'))) {
        return fail(componentText("components.error.local_version_dir_outside").arg(dir));
    }
    const QList<Profile> profiles = scanProfiles(gameRoot);
    const Profile *profile = findProfileByDirectory(profiles, dir);
    if (!profile) return fail(componentText("components.error.local_version_invalid").arg(dir));
    const bool sameGameVersion = profile->baseId == plan.minecraft;
    if (QDir::cleanPath(QFileInfo(plan.versionDirectory).absoluteFilePath()) == dir) {
        return succeed(componentText("components.status.local_version_already").arg(profileTitle(*profile)));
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
    StateText done = componentText("components.status.local_version_adopted").arg(profileTitle(*profile));
    if (!sameGameVersion) {
        done = componentText("components.status.local_version_adopted_with_version_change").arg(profileTitle(*profile));
    }
    return applyPlan(id, next, done);
}