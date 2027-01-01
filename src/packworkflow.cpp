#include "packworkflow.h"
#include "packarchive.h"
#include "i18n.h"
#include "componentjars.h"
#include "componentstate.h"
#include "lwjglcomponents.h"
#include "optifinecompat.h"
#include "optifineinstall.h"
#include "optifinemeta.h"
#include "readiness.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
namespace packs {
namespace {

bool report(const Context &ctx, const LocalizedText &message, qint64 done = 0, qint64 total = 0)
{
    if (ctx.localizedProgress) ctx.localizedProgress(message, done, total);
    else if (ctx.progress) ctx.progress(message.render(), done, total);
    return !ctx.cancelled();
}

QString loaderKey(const mcmeta::LayeredVersion &v)
{
    if (v.loaderName.isEmpty()) return QStringLiteral("none");
    for (auto kind : {LoaderKind::Fabric, LoaderKind::Quilt, LoaderKind::LegacyFabric,
                      LoaderKind::Forge, LoaderKind::NeoForge, LoaderKind::LiteLoader}) {
        if (loaderKindName(kind) == v.loaderName) return loaderKindKey(kind);
    }
    return {};
}

bool usableTarget(const QString &path)
{
    if (!safePath(path)) return false;
    const auto first = path.section('/', 0, 0).toLower();
    return first != ".launcher" && first != "launcher_accounts.json" && first != "accounts.json"
        && first != "libraries" && first != "versions" && first != "assets";
}

bool lockedMod(const File &file)
{
    return (file.platform == "modrinth" || file.platform == "curseforge")
        && !file.projectId.trimmed().isEmpty() && !file.versionId.trimmed().isEmpty();
}

QString checksum(const QString &path)
{
    QFile input(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!input.open(QIODevice::ReadOnly) || !hash.addData(&input)) return {};
    return QString::fromLatin1(hash.result().toHex());
}


bool lowerHex64(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return pattern.match(value).hasMatch();
}

// 组件补丁/替换的 SHA256：优先 File.sha256，其次保留区路径 .lqj-patches/<hash>.jar。
QString componentHashOf(const File &file)
{
    const auto sha = file.sha256.trimmed().toLower();
    if (lowerHex64(sha)) return sha;
    static const QRegularExpression reservedPath(
        QStringLiteral("^\\.lqj-patches/([0-9a-f]{64})\\.jar$"));
    const auto match = reservedPath.match(file.path);
    return match.hasMatch() ? match.captured(1) : QString();
}

// 随包补丁的解析结果：path 是保留区相对路径，source 指向解包目录中的
// data/.lqj-patches/<hash>.jar（可能带一层包装目录前缀）。只认这一固定位置，
// 其他目录与普通游戏文件一律不当补丁复制。
bool reservedPackedPatch(const File &file, const QString &hash)
{
    if (file.path != QStringLiteral(".lqj-patches/") + hash + QStringLiteral(".jar")) return false;
    const auto suffix = QStringLiteral("data/.lqj-patches/") + hash + QStringLiteral(".jar");
    return file.source == suffix || file.source.endsWith(QStringLiteral("/") + suffix);
}

bool hasComponentKind(const File &file, const char *kind)
{
    return file.componentKind == QLatin1String(kind);
}

bool isComponentFile(const File &file)
{
    return hasComponentKind(file, "patch") || hasComponentKind(file, "replacement")
        || hasComponentKind(file, "optifine");
}

struct ComponentPatchSpec {
    QString hash, name;
    bool enabled = true;
    bool bundled = false;
};

// game.txt 的 components= 经 normalizeComponentPlan 校验后的结构化视图。
// patches 顺序即覆盖顺序；enabled=false 的项保留状态但不参与运行。
struct ComponentSpec {
    bool present = false;
    QString lwjgl, optiFine;
    QList<ComponentPatchSpec> patches;
    bool hasReplacement = false;
    QString replacementHash, replacementName;
    bool replacementEnabled = true;
};

bool readComponentSpec(Manifest *manifest, ComponentSpec *spec, LocalizedText *error)
{
    *spec = ComponentSpec{};
    QString normalized;
    QString externalError;
    if (!normalizeComponentPlan(manifest->componentPlan, manifest->minecraft, &normalized, &externalError)) {
        *error = LocalizedText::raw(externalError);
        return false;
    }
    manifest->componentPlan = normalized;
    if (normalized.size() == 0) return true;
    const auto document = QJsonDocument::fromJson(normalized.toUtf8());
    if (!document.isObject()) {
        *error = LocalizedText::keyed("packmeta.component.spec_not_json");
        return false;
    }
    const auto object = document.object();
    spec->present = true;
    spec->lwjgl = object.value(QStringLiteral("lwjgl")).toString();
    spec->optiFine = object.value(QStringLiteral("optiFine")).toString();
    for (const auto &value : object.value(QStringLiteral("patches")).toArray()) {
        const auto entry = value.toObject();
        ComponentPatchSpec patch;
        patch.hash = entry.value(QStringLiteral("hash")).toString().trimmed().toLower();
        patch.name = entry.value(QStringLiteral("name")).toString();
        patch.enabled = entry.value(QStringLiteral("enabled")).toBool(true);
        patch.bundled = entry.value(QStringLiteral("bundled")).toBool(false);
        spec->patches.append(patch);
    }
    const auto replacement = object.value(QStringLiteral("replacement"));
    if (replacement.isObject()) {
        const auto entry = replacement.toObject();
        spec->hasReplacement = true;
        spec->replacementHash = entry.value(QStringLiteral("hash")).toString().trimmed().toLower();
        spec->replacementName = entry.value(QStringLiteral("name")).toString();
        spec->replacementEnabled = entry.value(QStringLiteral("enabled")).toBool(true);
    }
    return true;
}

// 在写入任何实例文件前核对加载器、OptiFine 组合与组件声明：不支持的组合要明确拒绝，
// 不能把不匹配的版本或没有发布方依据的组合当作可用版本导入。
bool validateComponentChoices(const Manifest &manifest, const ComponentSpec &spec, LocalizedText *error)
{
    const auto family = manifest.loader.size() == 0 ? QStringLiteral("none") : manifest.loader;
    LoaderKind kind;
    if (!parseLoaderKind(family, &kind)
        || (kind != LoaderKind::None && manifest.loaderVersion.size() == 0)) {
        *error = LocalizedText::keyed("packmeta.component.unsupported_loader", {family});
        return false;
    }
    static const QRegularExpression buildId(QStringLiteral("^[A-Za-z0-9_+.~-]{1,160}$"));
    if (kind != LoaderKind::None && (!buildId.match(manifest.loaderVersion).hasMatch()
                                      || manifest.loaderVersion.contains(".."))) {
        *error = LocalizedText::keyed("packmeta.component.invalid_loader_version");
        return false;
    }
    if (spec.optiFine.size() > 0) {
        const auto build = optiFineBuild(manifest.minecraft, spec.optiFine);
        if (!build.isValid()) {
            *error = LocalizedText::keyed("packmeta.component.invalid_optifine_version", {spec.optiFine});
            return false;
        }
        const QString loaderValue = kind == LoaderKind::None ? QString() : loaderKindKey(kind);
        const auto compat = evaluateOptiFineCombination(manifest.minecraft, loaderValue,
                                                        manifest.loaderVersion, build, nullptr);
        if (!compat.installable()) {
            *error = compat.alternatives.size() > 0
                ? LocalizedText::keyed("packmeta.optifine.unsupported_with_alternatives",
                                       {compat.summary, compat.reason,
                                        LocalizedText::joined(compat.alternatives, "packmeta.common.alternative_separator").spec()})
                : LocalizedText::keyed("packmeta.optifine.unsupported", {compat.summary, compat.reason});
            return false;
        }
    }
    return true;
}

// A previously installed profile is reusable only for the exact game and loader build.
bool prepareGame(const Manifest &manifest, const Setup &setup, const Context &ctx,
                 Prepared *out, LocalizedText *error)
{
    const auto &base = setup.install;
    const auto family = manifest.loader.isEmpty() ? QStringLiteral("none") : manifest.loader;
    LoaderKind kind;
    if (!parseLoaderKind(family, &kind) || (kind != LoaderKind::None && manifest.loaderVersion.isEmpty())) {
        *error = LocalizedText::keyed("packmeta.component.unsupported_loader", {family});
        return false;
    }
    static const QRegularExpression buildId(QStringLiteral("^[A-Za-z0-9_+.~-]{1,160}$"));
    if (kind != LoaderKind::None && (!buildId.match(manifest.loaderVersion).hasMatch()
                                      || manifest.loaderVersion.contains(".."))) {
        *error = LocalizedText::keyed("packmeta.component.invalid_loader_version");
        return false;
    }
    report(ctx, LocalizedText::keyed("packmeta.progress.check_installed"));
    const QDir versions(base.gameRoot + "/versions");
    const auto profiles = versions.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto &profile : profiles) {
        if (ctx.cancelled()) return false;
        if (!profile.fileName().contains(manifest.minecraft)) continue;
        mcmeta::LayeredVersion v;
        if (!mcmeta::resolveVersion(profile.absoluteFilePath(), &v) || v.baseId != manifest.minecraft
            || loaderKey(v) != family || (kind != LoaderKind::None && v.loaderVersion != manifest.loaderVersion)
            || (kind == LoaderKind::None && v.layered)) continue;
        const auto ready = checkLocalGame(profile.absoluteFilePath(), base.systemJava).result();
        if (ready.ready() && QFileInfo(ready.javaExecutable).isFile()) {
            out->versionDirectory = profile.absoluteFilePath();
            out->java = ready.javaExecutable;
            return true;
        }
    }
    if (!report(ctx, LocalizedText::keyed("packmeta.progress.read_version_list"))) return false;
    const auto catalog = loadCatalog(setup.catalog.fetch, setup.catalog.cache, base.source).result();
    if (!catalog.ok()) { *error = LocalizedText::raw(catalog.error); return false; }
    InstallRequest request;
    for (const auto &version : catalog.versions) {
        if (version.id == manifest.minecraft) { request.version = version; break; }
    }
    if (request.version.id.isEmpty()) {
        *error = LocalizedText::keyed("packmeta.game.version_missing", {manifest.minecraft});
        return false;
    }
    request.cache = setup.catalog.cache;
    request.fetch = setup.catalog.fetch;
    request.download = base.download;
    request.downloadOptions = setup.options;
    request.downloadOptions.cancel = ctx.cancel;
    request.cancel = ctx.cancel;
    request.source = base.source;
    request.gameRoot = base.gameRoot;
    request.reuseRoot = setup.catalog.reuseRoot;
    request.javaRoot = base.javaRoot;
    request.systemJava = base.systemJava;
    request.allowJavaDownload = setup.allowJavaDownload;
    request.loader = {kind, manifest.loaderVersion};
    request.installerRunner = request.forgeInstaller = base.forgeInstaller;
    if (!report(ctx, LocalizedText::keyed("packmeta.progress.install_base", {manifest.minecraft}))) return false;
    const auto result = installVersion(request).result();
    if (!result.ok || (kind != LoaderKind::None && !result.loaderInstalled)) {
        *error = result.error.isEmpty() ? LocalizedText::keyed("packmeta.game.loader_install_failed") : LocalizedText::raw(result.error);
        return false;
    }
    out->versionDirectory = result.versionDirectory;
    out->java = result.java.executable;
    return true;
}

bool saveMetadata(const Preview &preview, const QString &directory, LocalizedText *error)
{
    // Only keep verifiable origin IDs. Do not persist download URLs, local paths or credentials.
    const auto &m = preview.manifest;
    QJsonObject sources;
    for (const auto &entry : preview.entries) {
        if (!entry.selected || !lockedMod(entry.file) || !entry.file.path.startsWith("mods/")) continue;
        auto file = entry.file;
        file.sha256 = checksum(directory + "/" + file.path);
        if (!file.sha256.isEmpty()) sources.insert(file.path, modLine(file));
    }
    const auto data = QJsonDocument(QJsonObject{{"version", m.version}, {"description", m.description},
                                                 {"mods", sources}}).toJson(QJsonDocument::Compact);
    QFile file(directory + "/.launcher/pack.json");
    if (!QDir().mkpath(directory + "/.launcher") || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        || file.write(data) != data.size() || !file.flush()) {
        *error = LocalizedText::keyed("packmeta.metadata.save_failed");
        return false;
    }
    return true;
}


// 玩家手选的组件 JAR：先核对 SHA256（与清单声明一致）再导入内容寻址缓存；失败原因
// 写回条目，供界面展示后重新选择。绝不执行或解包到游戏目录。
LocalizedText verifyManualComponent(const QString &selectedPath, const QString &expectedHash,
                                    const LocalizedText &label, const QString &instanceDir)
{
    const QFileInfo info(selectedPath);
    if (selectedPath.trimmed().size() == 0 || !info.exists() || !info.isFile() || info.isSymLink())
        return LocalizedText::keyed("packmeta.component.manual_file_not_found", {label.spec()});
    const auto actual = checksum(info.absoluteFilePath());
    if (actual.size() == 0)
        return LocalizedText::keyed("packmeta.component.manual_file_unreadable", {label.spec()});
    if (actual != expectedHash)
        return LocalizedText::keyed("packmeta.component.manual_checksum_mismatch", {label.spec()});
    QString imported;
    QString importError;
    if (!components::importArtifact(instanceDir, info.absoluteFilePath(), &imported, &importError)
        || imported != expectedHash) {
        const LocalizedText why = importError.size() > 0
            ? LocalizedText::raw(importError)
            : LocalizedText::keyed("packmeta.common.unverifiable_content");
        return LocalizedText::keyed("packmeta.component.manual_jar_unusable",
                                    {label.spec(), why.spec()});
    }
    return {};
}

// 组件补件核对：返回 false 表示计划本身不一致（硬错误）；缺件/校验失败计入 missing，
// 并在对应条目上写明原因，供界面展示后重新选择。随包补丁按保留区读取并写入实例缓存；
// 未随包的补丁/替换只接受 SHA256 匹配的本地文件；OptiFine 只接受匹配构建的官方安装包；
// 禁用项保留状态与哈希，不要求本地文件、不参与运行。
bool prepareComponents(Preview *preview, const ComponentSpec &spec, const QString &instanceDir,
                       components::Plan *plan, int *missing, QString *optiFinePackage,
                       LocalizedText *error)
{
    const QFileInfo packRoot(preview->root);
    auto findEntry = [preview](const char *kind, const QString &hash, const QString &optiFineBuildId) {
        for (int i = 0; i < preview->entries.size(); ++i) {
            const auto &file = preview->entries[i].file;
            if (!hasComponentKind(file, kind)) continue;
            if (kind == QLatin1String("optifine")) {
                if (file.versionId == optiFineBuildId) return i;
                continue;
            }
            if (componentHashOf(file) == hash) return i;
        }
        return -1;
    };
    auto failEntry = [preview, missing](int index, const LocalizedText &message) {
        if (index >= 0) {
            preview->entries[index].errorText = message;
            preview->entries[index].error = message.render();
        }
        ++*missing;
    };
    auto clearEntryError = [preview](int index) {
        if (index < 0) return;
        preview->entries[index].error.clear();
        preview->entries[index].errorText = LocalizedText();
    };

    // 补丁按声明顺序处理：顺序即覆盖顺序。
    for (const auto &patch : std::as_const(spec.patches)) {
        const int index = findEntry("patch", patch.hash, {});
        const bool packed = index >= 0 && preview->entries.at(index).file.source.size() > 0;
        if (packed) {
            auto &entry = preview->entries[index];
            const QFileInfo source(preview->root + "/" + entry.file.source);
            const bool inside = source.absoluteFilePath().startsWith(packRoot.absoluteFilePath() + "/");
            LocalizedText problem;
            const QString actual = (source.exists() && source.isFile() && !source.isSymLink() && inside)
                ? checksum(source.absoluteFilePath()) : QString();
            if (actual.size() == 0)
                problem = LocalizedText::keyed("packmeta.component.bundled_patch_unavailable");
            else if (actual != patch.hash)
                problem = LocalizedText::keyed("packmeta.component.bundled_patch_checksum_failed");
            else {
                QString imported;
                QString importError;
                if (!components::importArtifact(instanceDir, source.absoluteFilePath(), &imported, &importError)
                    || imported != patch.hash) {
                    const LocalizedText why = importError.size() > 0
                        ? LocalizedText::raw(importError)
                        : LocalizedText::keyed("packmeta.common.unverifiable_content");
                    problem = LocalizedText::keyed("packmeta.component.bundled_patch_unusable", {why.spec()});
                }
            }
            if (!problem.isEmpty()) {
                if (!entry.selected) {
                    // 玩家在预览里取消勾选（禁用）的随包补丁不要求缓存完整，只保留禁用状态。
                    clearEntryError(index);
                    plan->patches.append(components::Patch{patch.hash, patch.name, false});
                    continue;
                }
                failEntry(index, problem);
                continue;
            }
            clearEntryError(index);
            plan->patches.append(components::Patch{patch.hash, patch.name, entry.selected});
            continue;
        }
        if (!patch.enabled) {
            // 禁用的未随包补丁保留状态、哈希与文件名，不要求本地文件，也不影响运行。
            plan->patches.append(components::Patch{patch.hash, patch.name, false});
            continue;
        }
        if (index < 0) {
            *error = LocalizedText::keyed("packmeta.component.missing_patch_entry", {patch.name});
            return false;
        }
        auto &entry = preview->entries[index];
        const auto selected = entry.replacement.trimmed();
        const LocalizedText problem = selected.size() == 0
            ? LocalizedText::keyed("packmeta.component.patch_not_bundled")
            : verifyManualComponent(selected, patch.hash, LocalizedText::keyed("packmeta.component.patch"), instanceDir);
        if (!problem.isEmpty()) {
            failEntry(index, problem);
            continue;
        }
        clearEntryError(index);
        entry.replacement = selected;
        plan->patches.append(components::Patch{patch.hash, patch.name, true});
    }

    // 客户端替换 JAR：不可随包；启用时按 SHA256 手选补齐，禁用时保留哈希与文件名。
    if (spec.hasReplacement) {
        const int index = findEntry("replacement", spec.replacementHash, {});
        if (!spec.replacementEnabled) {
            plan->replacement = spec.replacementHash;
            plan->replacementName = spec.replacementName;
            plan->replacementEnabled = false;
        } else if (index < 0) {
            *error = LocalizedText::keyed("packmeta.component.missing_replacement_entry");
            return false;
        } else {
            auto &entry = preview->entries[index];
            const auto selected = entry.replacement.trimmed();
            const LocalizedText problem = selected.size() == 0
                ? LocalizedText::keyed("packmeta.component.replacement_not_bundled")
                : verifyManualComponent(selected, spec.replacementHash, LocalizedText::keyed("packmeta.component.replacement"), instanceDir);
            if (!problem.isEmpty()) {
                failEntry(index, problem);
            } else {
                clearEntryError(index);
                entry.replacement = selected;
                plan->replacement = spec.replacementHash;
                plan->replacementName = spec.replacementName;
                plan->replacementEnabled = true;
            }
        }
    }

    // OptiFine 安装包：受版权约束不可随包，只接受与清单游戏版本、构建一致的官方安装包。
    if (spec.optiFine.size() > 0) {
        const int index = findEntry("optifine", {}, spec.optiFine);
        if (index < 0) {
            *error = LocalizedText::keyed("packmeta.component.missing_optifine_entry");
            return false;
        }
        auto &entry = preview->entries[index];
        const auto selected = entry.replacement.trimmed();
        const auto build = optiFineBuild(preview->manifest.minecraft, spec.optiFine);
        LocalizedText problem;
        if (selected.size() == 0) {
            problem = LocalizedText::keyed("packmeta.component.optifine_package_not_bundled",
                                           {preview->manifest.minecraft, build.displayName});
        } else {
            const QFileInfo info(selected);
            OptiFinePackage package;
            QString why;
            if (!info.exists() || !info.isFile() || info.isSymLink())
                problem = LocalizedText::keyed("packmeta.component.optifine_package_not_found");
            else if (!inspectOptiFinePackage(info.absoluteFilePath(), &package, &why))
                problem = LocalizedText::keyed("packmeta.component.optifine_package_unusable", {why});
            else if (!optiFinePackageMatches(package, build, &why))
                problem = LocalizedText::keyed("packmeta.component.optifine_package_mismatch", {why});
            else {
                *optiFinePackage = info.absoluteFilePath();
                clearEntryError(index);
            }
        }
        if (!problem.isEmpty()) failEntry(index, problem);
    }
    return true;
}

// 基础游戏（原版或加载器）与 OptiFine/LWJGL 组件：独立 OptiFine 复用已完整就绪的
// 同名版本目录，否则走官方安装流程；组合只接受发布方记载的精确组合（已在前一步
// 拦截），把官方安装器产出的受管模组缓存进实例并按哈希放入暂存实例 mods/，
// 不覆盖同名无关文件；请求的 LWJGL 必须能在本机按同代兼容规则满足。
bool prepareGameComponents(const Manifest &manifest, const Setup &setup, const Context &ctx,
                           Prepared *out, components::Plan *plan, const QString &instanceDir,
                           const QString &optiFinePackage, LocalizedText *error)
{
    const auto family = manifest.loader.size() == 0 ? QStringLiteral("none") : manifest.loader;
    LoaderKind kind;
    if (!parseLoaderKind(family, &kind)) {
        *error = LocalizedText::keyed("packmeta.component.unsupported_loader", {family});
        return false;
    }
    const auto &base = setup.install;
    const bool hasOptiFine = plan->optiFine.size() > 0;
    const auto optiFineRelease = hasOptiFine ? optiFineBuild(manifest.minecraft, plan->optiFine)
                                             : OptiFineBuild{};

    // 独立 OptiFine：已有同游戏版本、同构建且检查完整的 OptiFine 版本目录时直接复用，
    // 不重新运行官方安装器，也绝不把原版版本目录当成已安装 OptiFine 的实例。
    bool reusedOptiFine = false;
    if (hasOptiFine && kind == LoaderKind::None && optiFineRelease.isValid()) {
        const auto fullId = optiFineRelease.fullId();
        const auto profile = base.gameRoot + "/versions/" + fullId;
        if (QFileInfo(profile).isDir() && !QFileInfo(profile).isSymLink()
            && optiFineProfileReady(base.gameRoot, fullId)) {
            const auto ready = checkLocalGame(profile, base.systemJava).result();
            if (!ctx.cancelled() && ready.ready() && QFileInfo(ready.javaExecutable).isFile()) {
                out->versionDirectory = profile;
                out->java = ready.javaExecutable;
                reusedOptiFine = true;
            }
        }
    }
    if (!reusedOptiFine && !prepareGame(manifest, setup, ctx, out, error)) return false;
    if (ctx.cancelled()) return false;

    if (hasOptiFine) {
        const auto cacheDirectory = base.gameRoot + "/.launcher/cache";
        if (kind == LoaderKind::None) {
            if (!reusedOptiFine) {
                OptiFinePlanRequest request;
                request.gameRoot = base.gameRoot;
                request.build = optiFineRelease;
                request.cacheDirectory = cacheDirectory;
                OptiFineInstallPlan optiFinePlan;
                QString why;
                if (!buildOptiFineInstallPlan(request, &optiFinePlan, &why)) {
                    *error = LocalizedText::keyed("packmeta.optifine.not_ready", {why});
                    return false;
                }
                OptiFineInstallSetup install;
                install.javaExecutable = out->java;
                install.packagePath = optiFinePackage;
                install.download = base.download;
                install.progress = [&ctx](const QString &phase) {
                    if (ctx.progress) ctx.progress(phase, 0, 0);
                };
                OptiFineInstallResult installed;
                if (!report(ctx, LocalizedText::keyed("packmeta.progress.install_optifine", {optiFineRelease.build}))
                    || !installOptiFine(optiFinePlan, install, &installed, &why)) {
                    if (!ctx.cancelled()) {
                        const LocalizedText reason = why.size() > 0
                            ? LocalizedText::raw(why)
                            : LocalizedText::keyed("packmeta.optifine.install_incomplete");
                        *error = LocalizedText::keyed("packmeta.optifine.not_ready", {reason.spec()});
                    }
                    return false;
                }
                out->versionDirectory = installed.versionDirectory;
            }
        } else {
            // 组合（Forge/NeoForge）：官方安装器在隔离目录生成已打补丁的 OptiFine 库，
            // 作为受管模组由加载器从实例 mods/ 加载；不把安装包直接放入 mods/。
            OptiFineForgeInstallRequest request;
            request.gameRoot = base.gameRoot;
            request.loaderName = loaderKindName(kind);
            request.javaExecutable = out->java;
            request.build = optiFineRelease;
            request.cacheDirectory = cacheDirectory;
            request.packagePath = optiFinePackage;
            request.download = base.download;
            request.progress = [&ctx](const QString &phase) {
                if (ctx.progress) ctx.progress(phase, 0, 0);
            };
            OptiFineForgeInstallResult installed;
            QString why;
            if (!report(ctx, LocalizedText::keyed("packmeta.progress.install_optifine_combo",
                                                  {optiFineRelease.build, loaderKindName(kind)}))
                || !installOptiFineForForge(request, &installed, &why)) {
                if (!ctx.cancelled()) {
                    const LocalizedText reason = why.size() > 0
                        ? LocalizedText::raw(why)
                        : LocalizedText::keyed("packmeta.optifine.combo_install_incomplete");
                    *error = LocalizedText::keyed("packmeta.optifine.not_ready", {reason.spec()});
                }
                return false;
            }
            QString hash;
            QString importError;
            if (installed.packagePath.size() == 0 || installed.fileName.size() == 0
                || !components::importArtifact(instanceDir, installed.packagePath, &hash, &importError)
                || !lowerHex64(hash)) {
                const LocalizedText reason = importError.size() > 0
                    ? LocalizedText::raw(importError)
                    : LocalizedText::keyed("packmeta.common.unverifiable_content");
                *error = LocalizedText::keyed("packmeta.optifine.mod_cache_failed", {reason.spec()});
                return false;
            }
            const auto target = instanceDir + "/mods/" + installed.fileName;
            const QFileInfo targetInfo(target);
            const bool exists = targetInfo.exists() || targetInfo.isSymLink();
            if (exists) {
                if (!targetInfo.isFile() || targetInfo.isSymLink() || checksum(target) != hash) {
                    *error = LocalizedText::keyed("packmeta.optifine.mod_conflict", {installed.fileName});
                    return false;
                }
            } else {
                const auto blob = components::artifactPath(instanceDir, hash);
                if (!QDir().mkpath(instanceDir + "/mods") || blob.size() == 0 || !QFileInfo(blob).isFile()
                    || !QFile::copy(blob, target) || checksum(target) != hash) {
                    QFile::remove(target);
                    *error = LocalizedText::keyed("packmeta.optifine.mod_place_failed");
                    return false;
                }
            }
            plan->optiFineMod = installed.fileName;
            plan->optiFineHash = hash;
        }
    }

    plan->versionDirectory = out->versionDirectory;
    plan->javaExecutable = out->java;

    if (plan->lwjgl.size() > 0) {
        mcmeta::LayeredVersion version;
        QString why;
        if (!mcmeta::resolveVersion(out->versionDirectory, &version, &why)) {
            *error = LocalizedText::keyed("packmeta.lwjgl.version_read_failed", {plan->lwjgl, why});
            return false;
        }
        QJsonObject adjusted = version.data;
        if (!components::applyLwjgl(&adjusted, base.gameRoot, plan->lwjgl, &why)) {
            *error = LocalizedText::keyed("packmeta.lwjgl.unsupported", {plan->lwjgl, why});
            return false;
        }
    }
    return true;
}

} // namespace
Preview inspectSource(const QString &source, const Context &ctx, LocalizedText *error)
{
    Preview p;
    const QUrl url(source);
    QString local = url.isLocalFile() ? url.toLocalFile() : source;
    const bool remote = url.scheme() == "https";
    if (!remote && !url.isLocalFile() && url.scheme().size() == 0 && !QDir::isAbsolutePath(local)) {
        *error = LocalizedText::keyed("packmeta.import.choose_source");
        return {};
    }
    p.temporary = std::make_shared<QTemporaryDir>();
    if (!p.temporary->isValid()) { *error = LocalizedText::raw(p.temporary->errorString()); return {}; }
    if (remote) {
        local = p.temporary->filePath("download");
        report(ctx, LocalizedText::keyed("packmeta.progress.downloading"));
        QString externalError;
        if (!fetchPack(url, local, ctx, &externalError)) { *error = LocalizedText::raw(externalError); return {}; }
    }
    const QFileInfo info(local);
    if (info.isSymLink() || (!info.isDir() && !info.isFile())) {
        *error = LocalizedText::keyed("packmeta.import.choose_readable_file");
        return {};
    }
    p.root = info.absoluteFilePath();
    if (info.isFile()) {
        p.root = p.temporary->filePath("source");
        report(ctx, LocalizedText::keyed("packmeta.progress.extracting"));
        QString externalError;
        if (!QDir().mkdir(p.root) || !unpack(local, p.root, ctx, &externalError)) {
            *error = LocalizedText::raw(externalError);
            return {};
        }
    }
    if (!report(ctx, LocalizedText::keyed("packmeta.progress.identifying"))) return {};
    {
        QString externalError;
        if (!parse(p.root, &p.manifest, &externalError)) { *error = LocalizedText::raw(externalError); return {}; }
    }
    if (p.manifest.minecraft.size() == 0) { *error = LocalizedText::keyed("packmeta.import.missing_game_version"); return {}; }
    // game.txt 的 components=：校验并规范化为紧凑单行，随后补上未随包组件的补齐项。
    ComponentSpec spec;
    if (!readComponentSpec(&p.manifest, &spec, error)
        || !validateComponentChoices(p.manifest, spec, error)) return {};

    QSet<QString> seen;
    QSet<QString> packedHashes;
    for (const File &file : std::as_const(p.manifest.files)) {
        if (isComponentFile(file)) {
            // pack-meta 只为随包补丁（data/.lqj-patches/<hash>.jar）设置 componentKind=patch；
            // 它们不按普通游戏文件复制，而是核对后写入实例组件缓存。
            if (!hasComponentKind(file, "patch")) {
                *error = LocalizedText::keyed("packmeta.import.unsupported_component_kind", {file.path});
                return {};
            }
            const auto hash = componentHashOf(file);
            const ComponentPatchSpec *declared = nullptr;
            for (const auto &patch : std::as_const(spec.patches))
                if (patch.hash == hash) { declared = &patch; break; }
            if (hash.size() == 0 || !reservedPackedPatch(file, hash)) {
                *error = LocalizedText::keyed("packmeta.import.bundled_patch_bad_location", {file.path});
                return {};
            }
            if (!declared) {
                *error = LocalizedText::keyed("packmeta.import.bundled_patch_undeclared", {file.path});
                return {};
            }
            if (!declared->bundled) {
                *error = LocalizedText::keyed("packmeta.import.bundled_patch_not_marked", {declared->name});
                return {};
            }
            if (packedHashes.contains(hash)) {
                *error = LocalizedText::keyed("packmeta.import.duplicate_patch", {hash.left(12)});
                return {};
            }
            packedHashes.insert(hash);
            File entry = file;
            entry.title = declared->name;
            entry.sha256 = declared->hash;
            // 初始勾选状态来自组件声明的 enabled；取消勾选即禁用该补丁。
            p.entries.append(Selection{entry, declared->enabled, {}, {}});
            continue;
        }
        const auto key = file.path.normalized(QString::NormalizationForm_C).toCaseFolded();
        if ((key.size() > 0 && (!usableTarget(file.path) || seen.contains(key)))
            || (file.source.size() > 0 && (key.size() == 0 || !safePath(file.source)))) {
            *error = LocalizedText::keyed("packmeta.import.unsafe_or_duplicate_path", {file.path});
            return {};
        }
        if (key.size() > 0) seen.insert(key);
        p.entries.append(Selection{file, file.required, {}, {}});
    }
    // 未随包的有效组件由导入端补为缺件条目（无 source、required=true）：界面沿用现有的
    // 「补齐文件…」手选流程，按 SHA256 / OptiFine 构建核对，不能静默忽略或当普通文件复制。
    for (const auto &patch : std::as_const(spec.patches)) {
        if (packedHashes.contains(patch.hash) || !patch.enabled) continue;
        File file;
        file.componentKind = QStringLiteral("patch");
        file.sha256 = patch.hash;
        file.title = patch.name;
        file.required = true;
        p.entries.append(Selection{file, true, {}, {}});
    }
    if (spec.hasReplacement && spec.replacementEnabled) {
        File file;
        file.componentKind = QStringLiteral("replacement");
        file.sha256 = spec.replacementHash;
        file.title = spec.replacementName;
        file.required = true;
        p.entries.append(Selection{file, true, {}, {}});
    }
    if (spec.optiFine.size() > 0) {
        File file;
        file.componentKind = QStringLiteral("optifine");
        file.versionId = spec.optiFine;
        const LocalizedText entryTitle = LocalizedText::keyed(
            "packmeta.optifine.entry_title",
            {optiFineBuild(p.manifest.minecraft, spec.optiFine).displayName});
        file.title = entryTitle.render();
        file.required = true;
        Selection row{file, true, {}, {}};
        row.titleText = entryTitle;
        p.entries.append(row);
    }
    return p;
}
Prepared prepare(Preview *preview, const Setup &setup, const Context &ctx, LocalizedText *error)
{
    Prepared p;
    const auto root = setup.install.gameRoot + "/instances";
    if (setup.install.gameRoot.size() == 0 || !QDir().mkpath(root) || QFileInfo(root).isSymLink()) {
        *error = LocalizedText::keyed("packmeta.import.instance_dir_unavailable");
        return {};
    }
    p.staging = std::make_shared<QTemporaryDir>(root + "/.pack-XXXXXX");
    if (!p.staging->isValid()) { *error = LocalizedText::raw(p.staging->errorString()); return {}; }
    const QString target = p.staging->filePath("instance");
    for (const auto &dir : {"mods", "saves", "config"}) {
        if (!QDir().mkpath(target + "/" + dir)) { *error = LocalizedText::keyed("packmeta.import.create_staging_failed"); return {}; }
    }
    // 组件声明与不支持的组合在复制任何文件、安装任何内容之前先核对。
    ComponentSpec spec;
    if (!readComponentSpec(&preview->manifest, &spec, error)
        || !validateComponentChoices(preview->manifest, spec, error)) {
        return {};
    }
    components::Plan plan;
    plan.minecraft = preview->manifest.minecraft;
    const auto family = preview->manifest.loader.size() == 0 ? QStringLiteral("none") : preview->manifest.loader;
    LoaderKind kind;
    if (parseLoaderKind(family, &kind)) {
        plan.loader = kind == LoaderKind::None ? QStringLiteral("none") : loaderKindKey(kind);
        plan.loaderVersion = kind == LoaderKind::None ? QString() : preview->manifest.loaderVersion;
    }
    plan.lwjgl = spec.lwjgl;
    plan.optiFine = spec.optiFine;

    int missing = 0;
    QSet<QString> used;
    for (int i = 0; i < preview->entries.size(); ++i) {
        auto &entry = preview->entries[i];
        entry.error.clear();
        entry.errorText = LocalizedText();
        if (!entry.selected || isComponentFile(entry.file)) continue;
        auto &file = entry.file;
        if (!report(ctx, LocalizedText::keyed(
                        "packmeta.progress.preparing",
                        {file.path.size() == 0 ? file.title : file.path}),
                    i, preview->entries.size())) return {};
        QString sourceRoot = preview->root, source = file.source;
        if (source.size() == 0) {
            sourceRoot = preview->temporary->filePath(QStringLiteral("item-%1").arg(i));
            // 只有本轮没有显式手选文件时才复用上一轮的暂存结果；显式手选文件每轮都要重新校验，
            // 不能被旧缓存顶替。可复用的缓存必须是暂存目录内的普通文件（非符号链接/特殊文件）。
            const QFileInfo cachedFile(sourceRoot + "/" + file.path);
            const bool cached = entry.replacement.trimmed().size() == 0 && file.path.size() > 0
                && usableTarget(file.path) && cachedFile.isFile() && !cachedFile.isSymLink();
            if (!cached) {
                if (QFileInfo::exists(sourceRoot) && !QDir(sourceRoot).removeRecursively()) {
                    *error = LocalizedText::keyed("packmeta.import.cleanup_staging_failed"); return {};
                }
                if (!QDir().mkdir(sourceRoot)) { *error = LocalizedText::keyed("packmeta.import.stage_download_failed"); return {}; }
                File resolved = file;
                if (!materialize(&resolved, entry.replacement, sourceRoot, ctx, &entry.error)) {
                    if (ctx.cancelled()) return {};
                    QDir(sourceRoot).removeRecursively();
                    // materialize 失败原因来自下载/网络等外部模块时原样直通；缺省才用本地化提示。
                    entry.errorText = entry.error.size() == 0
                        ? LocalizedText::keyed("packmeta.import.choose_file_manually")
                        : LocalizedText::raw(entry.error);
                    entry.error = entry.errorText.render();
                    ++missing;
                    continue;
                }
                file = resolved;
            }
            source = file.path;
        }
        const auto key = file.path.normalized(QString::NormalizationForm_C).toCaseFolded();
        if (!usableTarget(file.path) || used.contains(key)) {
            *error = LocalizedText::keyed("packmeta.import.unsafe_target_path", {file.path});
            return {};
        }
        used.insert(key);
        QString externalError;
        if (!copyFile(sourceRoot, source, target, file.path, ctx, &externalError)) {
            *error = LocalizedText::raw(externalError);
            return {};
        }
    }
    // 组件：随包补丁按保留区读取并写入实例缓存；未随包的补丁/替换/OptiFine 按声明核对手选文件。
    QString optiFinePackage;
    if (!prepareComponents(preview, spec, target, &plan, &missing, &optiFinePackage, error)) return {};
    if (missing) {
        *error = LocalizedText::keyed("packmeta.import.missing_files", {missing});
        return {};
    }
    if (ctx.cancelled() || !saveMetadata(*preview, target, error)
        || !prepareGameComponents(preview->manifest, setup, ctx, &p, &plan, target,
                                  optiFinePackage, error)) {
        return {};
    }
    p.components = plan;
    return p;
}
GameInstance commit(InstanceStore &store, const InstanceRequest &request,
                    const Prepared &prepared, LocalizedText *error)
{
    store.load(); // Another window may have added or edited an instance while we were downloading.
    QString externalError;
    if (!store.storageAvailable(&externalError)) { *error = LocalizedText::raw(externalError); return {}; }
    const auto previous = store.selected().id;
    // 准备好的组件方案在提交时交给 InstanceStore::create 写入实例索引；
    // 游戏版本与 Java 字段与现有实例字段保持同步。
    InstanceRequest effective = request;
    if (prepared.components.versionDirectory.size() > 0
        || prepared.components.minecraft.size() > 0) {
        effective.components = prepared.components;
        if (effective.components.versionDirectory.size() == 0)
            effective.components.versionDirectory = effective.versionDirectory;
        if (effective.components.javaExecutable.size() == 0)
            effective.components.javaExecutable = effective.javaExecutable;
    }
    const auto created = store.create(effective, &externalError);
    if (!created.isValid() || !prepared.staging) {
        if (!created.isValid()) *error = LocalizedText::raw(externalError);
        return created;
    }
    const auto empty = prepared.staging->filePath("empty");
    QDir dir;
    if (dir.rename(created.directory, empty)
        && dir.rename(prepared.staging->filePath("instance"), created.directory)) return created;
    LocalizedText failure = LocalizedText::keyed("packmeta.import.commit_failed");
    QString undo;
    if (!store.remove(created.id, &undo) || (previous.size() > 0 && !store.select(previous, &undo)))
        failure = LocalizedText::concat({failure, LocalizedText::raw(undo)});
    *error = failure;
    return {};
}

// ============================ 导出树与 LQJ 组件 ============================
// 本段是 forExport/exportSelected 及其紧邻辅助函数；导入准备在文件前部，互不改写。
// 导出树约定（与 PackController::exportItems 一致）：
//  - 扁平先序：目录行在前，随后是其子项；depth 顶层为 0，逐级 +1；
//  - selected=true 表示随包；未选中的 mods/ 下启用 .jar（含嵌套）默认 manifest，
//    其他普通文件与目录为 exclude；显式排除用 mode=exclude 区分于 manifest；
//  - 补丁是独立 isPatch 行（默认不选，选中即作者确认可分发），替换与 OptiFine 仅元数据；
//  - 敏感/内部名称由 packs::exportablePathFor 过滤，符号链接与特殊文件不进入导出树；
//  - 导出只把选中的文件叶与「选中空目录」交给 writeLqj，绝不传含未选兄弟的父目录。

namespace {

const QSet<QString> &exportDefaultDirs()
{
    static const QSet<QString> dirs{QStringLiteral("config"), QStringLiteral("defaultconfigs"),
                                    QStringLiteral("kubejs"), QStringLiteral("scripts"),
                                    QStringLiteral("resourcepacks"), QStringLiteral("shaderpacks")};
    return dirs;
}

// 旧版导出就排除的实例根部内容；其余敏感/内部名称统一由 packs::exportablePathFor 判断。
const QSet<QString> &exportTopSkipped()
{
    static const QSet<QString> names{QStringLiteral("natives"), QStringLiteral("servers.dat_old"),
                                     QStringLiteral("libraries"), QStringLiteral("versions"),
                                     QStringLiteral("assets"), QStringLiteral(".lqj-patches")};
    return names;
}

bool isExportJar(const QString &name)
{
    return name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive);
}

// 只有 mods/ 下（含嵌套目录）启用的 .jar 是模组；.jar.disabled 与其他文件是普通文件。
bool isExportModPath(const QString &path)
{
    return path.startsWith(QStringLiteral("mods/")) && isExportJar(path);
}

bool exportUnder(const QString &path, const QString &dir)
{
    return path.startsWith(dir + QLatin1Char('/'));
}

bool exportHash(const QString &hash)
{
    if (hash.size() != 64) return false;
    for (const QChar ch : hash) {
        const ushort c = ch.unicode();
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// 展示用纯文件名：只去掉路径片段；空名用哈希兜底。不用于 LQJ 组件声明。
QString exportDisplayName(const QString &name, const QString &hash)
{
    QString plain = name.trimmed();
    const int slash = qMax(plain.lastIndexOf(QLatin1Char('/')), plain.lastIndexOf(QLatin1Char('\\')));
    if (slash >= 0) plain = plain.mid(slash + 1).trimmed();
    return plain.isEmpty() ? (exportHash(hash) ? hash + QStringLiteral(".jar") : QStringLiteral("component.jar")) : plain;
}

// 与 packs::normalizeComponentPlan 的 validComponentName 对齐：单段 .jar 纯文件名，
// 首字符字母/数字/非 ASCII，只允许 ._+~- 与可显示字符，不含空格、路径、URL 或命令样字符。
bool exportComponentNameValid(const QString &name)
{
    if (name.isEmpty() || name.toUtf8().size() > 255) return false;
    if (name.trimmed() != name) return false;
    if (!name.endsWith(QStringLiteral(".jar"), Qt::CaseInsensitive)) return false;
    if (!safePath(name) || name.contains(QLatin1Char('/'))) return false;
    const ushort first = name.at(0).unicode();
    const bool firstAlpha = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z')
        || (first >= '0' && first <= '9') || first >= 0x80;
    if (!firstAlpha) return false;
    for (const QChar ch : name) {
        const ushort u = ch.unicode();
        if (u >= 0x80) {
            if (ch.isSpace() || !ch.isPrint()) return false;
            continue;
        }
        if (u < 0x20 || u == 0x7f) return false;
        const bool alpha = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
        const bool digit = u >= '0' && u <= '9';
        if (alpha || digit) continue;
        if (u == '.' || u == '_' || u == '+' || u == '~' || u == '-') continue;
        return false;
    }
    return true;
}

// LQJ 组件声明里的纯文件名：不合法时用哈希文件名兜底（导入端仍可按 SHA256 手动匹配）。
QString exportPlainName(const QString &name, const QString &hash)
{
    QString plain = name.trimmed();
    const int slash = qMax(plain.lastIndexOf(QLatin1Char('/')), plain.lastIndexOf(QLatin1Char('\\')));
    if (slash >= 0) plain = plain.mid(slash + 1).trimmed();
    if (exportComponentNameValid(plain)) return plain;
    return exportHash(hash) ? hash + QStringLiteral(".jar") : QStringLiteral("component.jar");
}

// lwjgl / optiFine 取值与 normalizeComponentPlan 的 validComponentToken 对齐。
bool exportComponentToken(const QString &value)
{
    const QString text = value.trimmed();
    if (text.isEmpty() || text.size() > 128) return false;
    for (int i = 0; i < text.size(); ++i) {
        const ushort u = text.at(i).unicode();
        const bool alpha = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
        const bool digit = u >= '0' && u <= '9';
        if (alpha || digit) continue;
        if (i > 0 && (u == '.' || u == '_' || u == '+' || u == '~' || u == '-')) continue;
        return false;
    }
    return true;
}
// 递归枚举实例目录。preview->entries 先放补丁行（isPatch），再追加本树；
// 本函数只追加树行；每完成一个目录立即按子项汇总 selected/partial/mode。
struct ExportTree
{
    Preview *preview = nullptr;
    QString root;
    QString optiFineMod;
    QJsonObject savedMods;
    LocalizedText error;

    void finishDir(int index)
    {
        auto &dir = preview->entries[index];
        bool hasDesc = false, allSelected = true, anySelected = false, anyManifest = false;
        for (int i = index + 1; i < preview->entries.size(); ++i) {
            const auto &entry = preview->entries.at(i);
            if (!exportUnder(entry.file.path, dir.file.path)) break;
            hasDesc = true;
            if (entry.isDir) {
                anySelected = anySelected || entry.selected || entry.partial;
                allSelected = allSelected && entry.selected && !entry.partial;
                anyManifest = anyManifest || entry.mode == QLatin1String("manifest");
            } else {
                const bool bundle = entry.selected || entry.mode == QLatin1String("bundle");
                anySelected = anySelected || bundle;
                allSelected = allSelected && bundle;
                anyManifest = anyManifest || entry.mode == QLatin1String("manifest");
            }
        }
        if (!hasDesc) {
            dir.partial = false;
            dir.mode = dir.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
            return;
        }
        dir.selected = allSelected;
        dir.partial = anySelected && !allSelected;
        dir.mode = dir.selected ? QStringLiteral("bundle")
            : ((dir.partial || anyManifest) ? QStringLiteral("manifest") : QStringLiteral("exclude"));
    }

    bool scan(const QString &dirRel, int selfIndex, int depth, bool defaultBundle)
    {
        const QString full = dirRel.isEmpty() ? root : root + QLatin1Char('/') + dirRel;
        const QFileInfo info(full);
        if (!info.isDir() || info.isSymLink() || !info.isReadable()) {
            error = LocalizedText::keyed("packmeta.export.read_dir_failed",
                                         {dirRel.isEmpty() ? QStringLiteral(".") : dirRel});
            return false;
        }
        const QFileInfoList children = QDir(full).entryInfoList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
            QDir::DirsFirst | QDir::Name);
        for (const QFileInfo &child : children) {
            const QString name = child.fileName();
            const QString rel = dirRel.isEmpty() ? name : dirRel + QLatin1Char('/') + name;
            if (dirRel.isEmpty() && exportTopSkipped().contains(name.toLower())) continue;
            if (child.isSymLink()) {
                // 不跟随、不导出链接；该目录不能再作为「空目录」整体交给 writeLqj。
                if (selfIndex >= 0) preview->entries[selfIndex].hasUnsupported = true;
                continue;
            }
            const bool isDir = child.isDir();
            if (!isDir && !child.isFile()) {
                if (selfIndex >= 0) preview->entries[selfIndex].hasUnsupported = true;
                continue;
            }
            if (!packs::exportablePathFor(rel, preview->manifest.minecraft)) continue;
            // 受管组合 OptiFine 模组由组件方案管理，绝不作为普通模组随包或进清单。
            if (!isDir && dirRel == QLatin1String("mods") && !optiFineMod.isEmpty() && name == optiFineMod)
                continue;
            const bool bundleDefault = dirRel.isEmpty() ? (isDir && exportDefaultDirs().contains(name)) : defaultBundle;
            if (isDir) {
                Selection row;
                row.isDir = true;
                row.depth = depth;
                row.file.path = rel;
                row.file.title = name;
                row.selected = bundleDefault;
                row.mode = bundleDefault ? QStringLiteral("bundle") : QStringLiteral("exclude");
                const int index = preview->entries.size();
                preview->entries.append(row);
                if (!scan(rel, index, depth + 1, bundleDefault)) return false;
                finishDir(index);
                continue;
            }
            Selection row;
            row.depth = depth;
            row.file.path = rel;
            row.file.title = name;
            if (isExportModPath(rel)) {
                row.isMod = true;
                row.selected = false;
                row.mode = QStringLiteral("manifest");
                // 复用 .launcher/pack.json 中仍与文件哈希一致的来源 ID（不保存下载地址）。
                const QString savedLine = savedMods.value(rel).toString();
                File known;
                QString parseError;
                if (!savedLine.isEmpty() && parseModLine(savedLine, &known, &parseError)
                    && known.path == rel && !known.sha256.isEmpty()
                    && known.sha256 == checksum(child.filePath())) {
                    row.file = known;
                    row.file.path = rel;
                    row.file.title = name;
                    row.file.required = true;
                    row.isMod = true;
                    row.selected = false;
                    row.mode = QStringLiteral("manifest");
                }
            } else {
                row.selected = bundleDefault;
                row.mode = bundleDefault ? QStringLiteral("bundle") : QStringLiteral("exclude");
            }
            preview->entries.append(row);
        }
        return true;
    }
};

} // namespace

Preview forExport(const GameInstance &instance, LocalizedText *error)
{
    Preview p;
    const QFileInfo root(instance.directory);
    if (!instance.isValid() || !root.isDir() || root.isSymLink()) {
        *error = LocalizedText::keyed("packmeta.export.instance_not_found");
        return {};
    }
    p.root = root.absoluteFilePath();
    auto &m = p.manifest;
    m.format = "LQJ";
    m.name = instance.name;
    m.icon = instance.icon;
    mcmeta::LayeredVersion version;
    {
        QString externalError;
        if (!mcmeta::resolveVersion(instance.versionDirectory, &version, &externalError)) {
            *error = LocalizedText::raw(externalError);
            return {};
        }
    }
    m.minecraft = version.baseId;
    m.loader = loaderKey(version);
    m.loaderVersion = version.loaderVersion;
    if (m.loader.isEmpty()) { *error = LocalizedText::keyed("packmeta.export.unknown_loader"); return {}; }

    // 已有组件（game.txt 的 components=）：补丁成为独立行（默认不随包），替换与 OptiFine 只进入元数据；
    // 补丁与替换的纯文件名必须合法且互不重复，无法直接使用时用哈希文件名兜底；
    // 旧实例没有 components 数据时由 components::current 从 layered metadata 自动补齐。
    const auto plan = components::current(instance);
    QSet<QString> usedNames;
    auto allocateName = [&usedNames](const QString &raw, const QString &hash) {
        QString name = exportPlainName(raw, hash);
        if (usedNames.contains(name.toLower())) name = exportPlainName(QString(), hash);
        if (usedNames.contains(name.toLower())) {
            const int dot = name.lastIndexOf(QLatin1Char('.'));
            const QString stem = dot > 0 ? name.left(dot) : name;
            for (int n = 2; n < 1000; ++n) {
                const QString candidate = stem + QLatin1Char('-') + QString::number(n) + QStringLiteral(".jar");
                if (!usedNames.contains(candidate.toLower())) { name = candidate; break; }
            }
        }
        usedNames.insert(name.toLower());
        return name;
    };
    QJsonObject planObject;
    planObject.insert(QStringLiteral("schema"), 1);
    if (exportComponentToken(plan.lwjgl)) planObject.insert(QStringLiteral("lwjgl"), plan.lwjgl.trimmed());
    if (exportComponentToken(plan.optiFine)) planObject.insert(QStringLiteral("optiFine"), plan.optiFine.trimmed());
    QSet<QString> seenHashes;
    QJsonArray patches;
    for (int i = 0; i < plan.patches.size(); ++i) {
        const auto &patch = plan.patches.at(i);
        const QString hash = patch.hash.trimmed().toLower();
        if (!exportHash(hash) || seenHashes.contains(hash)) continue;
        seenHashes.insert(hash);
        const QString name = allocateName(patch.name, hash);
        QJsonObject item;
        item.insert(QStringLiteral("hash"), hash);
        item.insert(QStringLiteral("name"), name);
        item.insert(QStringLiteral("enabled"), patch.enabled);
        item.insert(QStringLiteral("bundled"), false);
        patches.append(item);
        Selection row;
        row.isPatch = true;
        row.depth = 0;
        row.patchIndex = i;
        row.selected = false;
        row.mode = QStringLiteral("exclude");
        row.file.path = QStringLiteral(".lqj-patches/%1.jar").arg(hash);
        row.file.title = exportDisplayName(patch.name, hash);
        row.file.sha256 = hash;
        row.file.componentKind = QStringLiteral("patch");
        row.file.required = false;
        p.entries.append(row);
    }
    if (!patches.isEmpty()) planObject.insert(QStringLiteral("patches"), patches);
    const QString replacement = plan.replacement.trimmed().toLower();
    if (exportHash(replacement)) {
        QJsonObject item;
        item.insert(QStringLiteral("hash"), replacement);
        item.insert(QStringLiteral("name"), allocateName(plan.replacementName, replacement));
        item.insert(QStringLiteral("enabled"), plan.replacementEnabled);
        planObject.insert(QStringLiteral("replacement"), item);
    }
    const bool emptyPlan = !planObject.contains(QStringLiteral("lwjgl"))
        && !planObject.contains(QStringLiteral("optiFine")) && !planObject.contains(QStringLiteral("patches"))
        && !planObject.contains(QStringLiteral("replacement"));
    m.componentPlan = emptyPlan ? QString()
        : QString::fromUtf8(QJsonDocument(planObject).toJson(QJsonDocument::Compact));

    QJsonObject metadata;
    QFile saved(p.root + "/.launcher/pack.json");
    if (!QFileInfo(p.root + "/.launcher").isSymLink() && !QFileInfo(saved).isSymLink()
        && QFileInfo(saved).isFile() && saved.size() <= 8 * 1024 * 1024 && saved.open(QIODevice::ReadOnly))
        metadata = QJsonDocument::fromJson(saved.readAll()).object();
    m.version = metadata.value("version").toString();
    if (m.version.isEmpty()) m.version = "1.0.0";
    m.description = metadata.value("description").toString();

    ExportTree tree;
    tree.preview = &p;
    tree.root = p.root;
    tree.optiFineMod = plan.optiFineMod.trimmed();
    tree.savedMods = metadata.value("mods").toObject();
    if (!tree.scan({}, -1, 0, false)) {
        *error = tree.error;
        return {};
    }
    return p;
}

bool exportSelected(const Preview &preview, const QString &output, const Context &ctx, LocalizedText *error)
{
    auto m = preview.manifest;
    if (m.name.trimmed().isEmpty() || m.version.trimmed().isEmpty()) {
        *error = LocalizedText::keyed("packmeta.export.name_version_required");
        return false;
    }
    const QString root = QDir::cleanPath(QFileInfo(preview.root).absoluteFilePath());
    auto ancestorsSafe = [&root](const QString &relative) {
        QString current = root;
        const auto parts = relative.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (int i = 0; i + 1 < parts.size(); ++i) {
            current += QLatin1Char('/') + parts.at(i);
            const QFileInfo info(current);
            if (info.isSymLink() || !info.isDir()) return false;
        }
        return true;
    };
    auto pathKey = [](const QString &path) {
        return path.normalized(QString::NormalizationForm_C).toCaseFolded();
    };

    // 一次遍历分成：随包文件叶 / 随包空目录 / 仅清单模组（未选中的 .jar）。
    // 作者勾选随包优先：若同一路径既被勾选又有来源 ID，只随包、不写 mods.txt。
    // paths 保持预览顺序；emptyDirs 是其中「预览时为空」的目录子集，交给 writeLqj 的
    // 精确快照模式只写成空目录项、绝不递归扫描。
    QStringList paths;
    QStringList emptyDirs;
    QSet<QString> bundledKeys;
    m.files.clear();
    for (const auto &entry : preview.entries) {
        if (ctx.cancelled()) return false;
        if (entry.isPatch || entry.isDir) continue;
        // 随包优先：被勾选的模组 JAR 也在这里进入 data/，不会同时写进 mods.txt。
        if (!(entry.selected || entry.mode == QLatin1String("bundle"))) continue;
        if (entry.file.path.isEmpty()) { *error = LocalizedText::keyed("packmeta.export.invalid_path"); return false; }
        const QString key = pathKey(entry.file.path);
        if (bundledKeys.contains(key)) continue;
        bundledKeys.insert(key);
        paths << entry.file.path;
    }
    // 只传「选中空目录」；有子项的目录已由选中的叶精确表达，绝不整目录传入。
    for (int i = 0; i < preview.entries.size(); ++i) {
        const auto &entry = preview.entries.at(i);
        if (!entry.isDir || !(entry.selected || entry.mode == QLatin1String("bundle"))) continue;
        if (i + 1 < preview.entries.size()
            && exportUnder(preview.entries.at(i + 1).file.path, entry.file.path)) continue;
        if (entry.hasUnsupported || entry.file.path.isEmpty()) continue;
        const QString key = pathKey(entry.file.path);
        bool overlap = false;
        for (const QString &other : bundledKeys) {
            if (other == key || other.startsWith(key + QLatin1Char('/')) || key.startsWith(other + QLatin1Char('/'))) {
                overlap = true;
                break;
            }
        }
        if (overlap) continue;
        bundledKeys.insert(key);
        paths << entry.file.path;
        emptyDirs << entry.file.path;
    }
    for (const auto &entry : preview.entries) {
        if (ctx.cancelled()) return false;
        if (entry.isDir || entry.isPatch || !entry.isMod) continue;
        // 未勾选的启用 JAR 默认仅写清单；只有显式排除才不导出。
        if (entry.mode == QLatin1String("exclude")) continue;
        const QString key = pathKey(entry.file.path);
        if (bundledKeys.contains(key)) continue;
        auto f = entry.file;
        if (!lockedMod(f)) {
            *error = LocalizedText::keyed("packmeta.export.mod_source_unlocked", {f.path});
            return false;
        }
        if (!safePath(f.path) || !f.path.startsWith(QStringLiteral("mods/")) || !ancestorsSafe(f.path)) {
            *error = LocalizedText::keyed("packmeta.export.mod_file_unreadable", {f.path});
            return false;
        }
        const QString full = root + QLatin1Char('/') + f.path;
        const QFileInfo info(full);
        if (info.isSymLink() || !info.isFile()) {
            *error = LocalizedText::keyed("packmeta.export.mod_file_unreadable", {f.path});
            return false;
        }
        const auto hash = checksum(full);
        if (hash.isEmpty() || (!f.sha256.isEmpty() && hash != f.sha256)) {
            *error = LocalizedText::keyed("packmeta.export.mod_changed", {f.path});
            return false;
        }
        f.sha256 = hash;
        f.size = info.size();
        f.source.clear();
        f.componentKind.clear();
        m.files.append(f);
        bundledKeys.insert(key); // 永不重复清单
    }

    // 组件元数据：保留旧包兼容（无组件时不写 components=）。补丁 bundled 与行一致；
    // 只有作者勾选的补丁才从 components::artifactPath 读取缓存并随包，替换与 OptiFine 只有元数据。
    QJsonObject planObject;
    if (!m.componentPlan.isEmpty()) {
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(m.componentPlan.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            *error = LocalizedText::keyed("packmeta.export.invalid_component_plan");
            return false;
        }
        planObject = document.object();
    }
    const QJsonArray previousPatches = planObject.value(QStringLiteral("patches")).toArray();
    QList<const Selection *> patchRows;
    for (const auto &entry : preview.entries) if (entry.isPatch) patchRows.append(&entry);
    QMap<QString, QString> patchFiles;
    if (!patchRows.isEmpty()) {
        QJsonArray patches;
        QSet<QString> seenHashes;
        for (const Selection *row : std::as_const(patchRows)) {
            const QString hash = row->file.sha256.trimmed().toLower();
            if (seenHashes.contains(hash)) continue;
            const QString display = exportDisplayName(row->file.title, hash);
            if (!exportHash(hash)) {
                *error = LocalizedText::keyed("packmeta.export.invalid_patch_hash", {display});
                return false;
            }
            seenHashes.insert(hash);
            bool enabled = true;
            QString name;
            int match = -1;
            if (row->patchIndex >= 0 && row->patchIndex < previousPatches.size()
                && previousPatches.at(row->patchIndex).toObject().value(QStringLiteral("hash")).toString().toLower() == hash)
                match = row->patchIndex;
            else {
                for (int k = 0; k < previousPatches.size(); ++k) {
                    if (previousPatches.at(k).toObject().value(QStringLiteral("hash")).toString().toLower() == hash) {
                        match = k;
                        break;
                    }
                }
            }
            if (match >= 0) {
                // 名字与启用状态以 forExport 生成的声明为准（可能已做合法化/去重兜底）。
                const QJsonObject previous = previousPatches.at(match).toObject();
                name = previous.value(QStringLiteral("name")).toString();
                enabled = previous.value(QStringLiteral("enabled")).toBool(true);
            }
            if (name.isEmpty()) name = exportPlainName(row->file.title, hash);
            const bool bundle = row->selected || row->mode == QLatin1String("bundle");
            QJsonObject item;
            item.insert(QStringLiteral("hash"), hash);
            item.insert(QStringLiteral("name"), name);
            item.insert(QStringLiteral("enabled"), enabled);
            item.insert(QStringLiteral("bundled"), bundle);
            patches.append(item);
            if (!bundle) continue;
            const QString artifact = components::artifactPath(root, hash);
            const QFileInfo info(artifact);
            const QString componentsRoot = root + "/.launcher/components";
            if (artifact.isEmpty() || info.isSymLink() || !info.isFile()
                || !QDir::cleanPath(artifact).startsWith(QDir::cleanPath(componentsRoot) + QLatin1Char('/'))) {
                *error = LocalizedText::keyed("packmeta.export.patch_cache_missing", {display});
                return false;
            }
            patchFiles.insert(hash, QDir::cleanPath(artifact));
        }
        planObject.insert(QStringLiteral("patches"), patches);
    }
    const bool emptyPlan = planObject.isEmpty()
        || (!planObject.contains(QStringLiteral("lwjgl")) && !planObject.contains(QStringLiteral("optiFine"))
            && !planObject.contains(QStringLiteral("patches")) && !planObject.contains(QStringLiteral("replacement")));
    m.componentPlan = emptyPlan ? QString()
        : QString::fromUtf8(QJsonDocument(planObject).toJson(QJsonDocument::Compact));
    // 树形导出走精确快照：只把预览确认的叶文件与空目录交给 writeLqj，不传任何含未选
    // 兄弟的父目录；空目录只写空目录项、不再扫描，预览后的类型变化/符号链接会被拒绝，
    // 避免把预览后写入或替换进来的未授权内容打进包。
    Context snapshotCtx = ctx;
    snapshotCtx.exactSnapshot = true;
    snapshotCtx.snapshotDirs = emptyDirs;
    QString externalError;
    const bool ok = writeLqj(root, m, paths, output, snapshotCtx, &externalError, patchFiles);
    if (!ok) *error = LocalizedText::raw(externalError);
    return ok;
}

// ---- 兼容入口：旧 QString* 契约返回同一条文案在当前语言下的渲染结果 ----
Preview inspectSource(const QString &source, const Context &ctx, QString *error)
{
    LocalizedText text;
    Preview preview = inspectSource(source, ctx, &text);
    if (error) *error = text.render();
    return preview;
}

Prepared prepare(Preview *preview, const Setup &setup, const Context &ctx, QString *error)
{
    LocalizedText text;
    Prepared prepared = prepare(preview, setup, ctx, &text);
    if (error) *error = text.render();
    return prepared;
}

GameInstance commit(InstanceStore &store, const InstanceRequest &request,
                    const Prepared &prepared, QString *error)
{
    LocalizedText text;
    GameInstance item = commit(store, request, prepared, &text);
    if (error) *error = text.render();
    return item;
}

Preview forExport(const GameInstance &instance, QString *error)
{
    LocalizedText text;
    Preview preview = forExport(instance, &text);
    if (error) *error = text.render();
    return preview;
}

bool exportSelected(const Preview &preview, const QString &output, const Context &ctx, QString *error)
{
    LocalizedText text;
    const bool ok = exportSelected(preview, output, ctx, &text);
    if (error) *error = text.render();
    return ok;
}

} // namespace packs