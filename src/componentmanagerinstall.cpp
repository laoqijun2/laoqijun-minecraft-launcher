#include "componentmanager_p.h"
#include "i18n.h"

#include <QTimer>

using namespace componentmanager_detail;

namespace {

QString loaderLabel(const QString &loader, const QString &version)
{
    QString text = loaderDisplayName(loader);
    if (!version.isEmpty()) text += QLatin1Char(' ') + version;
    return text;
}

QString describePlan(const components::Plan &plan)
{
    QStringList parts;
    parts << QStringLiteral("Minecraft ") + (plan.minecraft.isEmpty() ? componentText("components.common.unknown") : plan.minecraft);
    const auto loader = canonicalLoader(plan.loader);
    if (loader != QStringLiteral("none")) parts << loaderLabel(loader, plan.loaderVersion);
    if (!plan.optiFine.isEmpty()) parts << QStringLiteral("OptiFine ") + plan.optiFine;
    if (!plan.lwjgl.isEmpty()) parts << QStringLiteral("LWJGL ") + plan.lwjgl;
    int enabledPatches = 0;
    for (const auto &patch : plan.patches) {
        if (patch.enabled && !patch.hash.isEmpty()) ++enabledPatches;
    }
    if (enabledPatches > 0) parts << componentText("components.plan.patch_count").arg(enabledPatches);
    if (!plan.replacement.isEmpty() && plan.replacementEnabled) parts << componentText("components.row.replacement.name");
    return parts.join(QStringLiteral(" · "));
}

bool sameSelection(const Selection &a, const Selection &b)
{
    return canonicalLoader(a.loader) == canonicalLoader(b.loader)
        && normalizeLoaderVersion(a.loader, a.minecraft, a.loaderVersion)
               == normalizeLoaderVersion(b.loader, b.minecraft, b.loaderVersion)
        && a.optiFine == b.optiFine;
}

OptiFineBuild optiFineBuildFor(const Selection &sel, const OptiFineCatalog *catalog)
{
    if (catalog && catalog->gameVersion == sel.minecraft) {
        if (const auto *entry = catalog->build(sel.optiFine)) return *entry;
    }
    return optiFineBuild(sel.minecraft, sel.optiFine, sel.optiFine.contains(QStringLiteral("_pre")));
}

StateText comboTitle(const QString &loader, const QString &loaderVersion, const QString &optiFine)
{
    return componentText("components.alternative.combo_title").arg(loaderLabel(loader, loaderVersion), optiFine);
}

StateText comboDescription(const QString &loader, const QString &loaderVersion, const QString &optiFine)
{
    if (loader == QStringLiteral("neoforge")) {
        return componentText("components.alternative.combo_description_neoforge")
            .arg(optiFine, loaderVersion, loaderDisplayName(loader));
    }
    return componentText("components.alternative.combo_description_forge")
        .arg(optiFine, loaderVersion);
}

} // namespace

namespace componentmanager_detail {

bool selectionConflicts(const components::Plan &plan, const Selection &pending,
                        const OptiFineCatalog *catalog, StateText *reason)
{
    const Selection sel{pending.minecraft, canonicalLoader(pending.loader),
                        normalizeLoaderVersion(pending.loader, pending.minecraft, pending.loaderVersion),
                        pending.optiFine};
    const bool core = components::hasCoreChange(plan);
    // 1. 加载器 + OptiFine：只有发布方明确兼容的组合才允许。
    if (!sel.optiFine.isEmpty() && sel.loader != QStringLiteral("none")) {
        const OptiFineBuild build = optiFineBuildFor(sel, catalog);
        const auto compat = evaluateOptiFineCombination(sel.minecraft, sel.loader, sel.loaderVersion, build, catalog);
        if (!compat.installable()) {
            if (reason) {
                QString text = !compat.reason.isEmpty() ? compat.reason : compat.summary;
                if (text.isEmpty())
                    text = componentText("components.error.optifine_loader_no_compat").arg(sel.optiFine, loaderDisplayName(sel.loader));
                *reason = StateText::raw(text);
            }
            return true;
        }
    }
    // 2. 补丁/替换 JAR 在 Forge/NeoForge 的 BootstrapLauncher 下无法生效：应用时拒绝。
    if (core && sel.loader != QStringLiteral("none") && loaderNeedsBootstrap(sel.loader, sel.minecraft)) {
        const bool sameAsCurrent = canonicalLoader(plan.loader) == sel.loader;
        if (!sameAsCurrent) {
            if (reason) *reason = componentText("components.error.bootstrap_cannot_switch_loader");
            return true;
        }
    }
    return false;
}

QList<Alternative> candidatesFor(const components::Plan &plan, const Selection &pending,
                                 const OptiFineCatalog *catalog, bool includeKeepCurrent)
{
    QList<Alternative> result;
    QSet<QString> seen;
    const Selection sel{pending.minecraft, canonicalLoader(pending.loader),
                        normalizeLoaderVersion(pending.loader, pending.minecraft, pending.loaderVersion),
                        pending.optiFine};
    const QString loader = sel.loader;
    const QString optiFine = sel.optiFine;

    auto add = [&](const StateText &title, const StateText &description, const QString &nextLoader,
                   const QString &nextVersion, const QString &nextOptiFine, bool keep) {
        const QString nextKey = canonicalLoader(nextLoader);
        const QString version = nextKey == QStringLiteral("none") ? QString()
            : normalizeLoaderVersion(nextKey, sel.minecraft, nextVersion);
        const Selection candidate{sel.minecraft, nextKey, version, nextOptiFine};
        if (!nextOptiFine.isEmpty()) {
            const auto of = optiFineBuildFor(candidate, catalog);
            if (!of.isValid()) return;
        }
        // 每个候选都要通过与安装时相同的冲突核对：不只是加载器与 OptiFine 的组合，
        // 已启用补丁/替换 JAR 与 BootstrapLauncher 的冲突也会淘汰候选。
        // 即使候选的加载器与当前相同，BootstrapLauncher 下补丁/替换仍无法生效（安装时会被拦下），
        // 因此这类选择不能作为“兼容候选”提供。
        if (components::hasCoreChange(plan) && nextKey != QStringLiteral("none")
            && loaderNeedsBootstrap(nextKey, candidate.minecraft))
            return;
        StateText ignored;
        if (selectionConflicts(plan, candidate, catalog, &ignored)) return;
        const QString key = nextKey + QLatin1Char('|') + version + QLatin1Char('|') + nextOptiFine;
        if (seen.contains(key)) return;
        seen.insert(key);
        Alternative alt;
        alt.title = title;
        alt.description = description;
        alt.identity = key;
        alt.selection = candidate;
        alt.keepCurrent = keep;
        result << alt;
    };

    if (!optiFine.isEmpty()) {
        // 1) 与所选 OptiFine 有官方配套记录的加载器组合（只列发布方明确兼容的）。
        if (catalog && catalog->gameVersion == sel.minecraft) {
            for (const auto &b : catalog->builds) {
                if (b.build != optiFine) continue;
                const auto of = optiFineBuild(sel.minecraft, b.build, b.build.contains(QStringLiteral("_pre")));
                if (b.forgeVersion.isEmpty()) {
                    const QString fv = normalizeLoaderVersion(QStringLiteral("forge"), sel.minecraft, b.forgeVersion);
                    const auto compat = evaluateOptiFineCombination(sel.minecraft, QStringLiteral("forge"), fv, of, catalog);
                    if (compat.installable())
                        add(comboTitle(QStringLiteral("forge"), fv, b.build),
                            comboDescription(QStringLiteral("forge"), fv, b.build),
                            QStringLiteral("forge"), fv, b.build, false);
                }
            }
        }
        // 与 optifinecompat.cpp 已核对的发布方事实一致的离线配套（1.20.1）。
        static const struct { const char *mc; const char *of; const char *loader; const char *version; } known[] = {
            {"1.20.1", "HD_U_I6", "forge", "47.2.18"},
            {"1.20.1", "HD_U_I6", "neoforge", "47.1.56"},
            {"1.20.1", "HD_U_I5", "forge", "47.0.35"},
        };
        for (const auto &k : known) {
            if (sel.minecraft != QLatin1String(k.mc) || optiFine != QLatin1String(k.of)) continue;
            const auto of = optiFineBuild(sel.minecraft, optiFine, optiFine.contains(QStringLiteral("_pre")));
            const auto compat = evaluateOptiFineCombination(sel.minecraft, QString::fromLatin1(k.loader),
                                                            QString::fromLatin1(k.version), of, catalog);
            if (!compat.installable()) continue;
            add(comboTitle(QString::fromLatin1(k.loader), QString::fromLatin1(k.version), optiFine),
                comboDescription(QString::fromLatin1(k.loader), QString::fromLatin1(k.version), optiFine),
                QString::fromLatin1(k.loader), QString::fromLatin1(k.version), optiFine, false);
        }
        // 2) 保留当前加载器（若已是加载器），改用与它兼容的 OptiFine 发行版（目录里有依据的）。
        if (loader != QStringLiteral("none") && catalog && catalog->gameVersion == sel.minecraft) {
            for (const auto &b : catalog->builds) {
                if (b.build == optiFine) continue;
                const auto of = optiFineBuild(sel.minecraft, b.build, b.build.contains(QStringLiteral("_pre")));
                const auto compat = evaluateOptiFineCombination(sel.minecraft, loader, sel.loaderVersion, of, catalog);
                if (!compat.installable()) continue;
                add(componentText("components.alternative.optifine_title").arg(b.build, loaderLabel(loader, sel.loaderVersion)),
                    componentText("components.alternative.optifine_description")
                        .arg(b.build, loaderDisplayName(loader), sel.loaderVersion,
                             loaderDisplayName(loader), optiFine),
                    loader, sel.loaderVersion, b.build, false);
            }
        }
        // 3) 独立 OptiFine：只涉及原版游戏与 Java，不需要加载器配对。
        add(componentText("components.alternative.standalone_title").arg(optiFine),
            componentText("components.alternative.standalone_description")
                .arg(sel.minecraft, optiFine),
            QStringLiteral("none"), QString(), optiFine, false);
    }
    // 4) 保留当前加载器，不使用 OptiFine。
    if (loader != QStringLiteral("none")) {
        add(componentText("components.alternative.keep_loader_title").arg(loaderLabel(loader, sel.loaderVersion)),
            componentText("components.alternative.keep_loader_description").arg(loaderLabel(loader, sel.loaderVersion)),
            loader, sel.loaderVersion, QString(), false);
    }
    // 5) 保留当前组件（不改动），适用于补丁/替换与 BootstrapLauncher 的冲突。
    // 只有已经存在真正可证明兼容的新候选时才附带“保留当前组件”；若没有兼容候选，
    // 原方案本就不改动，不把单纯保留现状当成新的兼容方案。
    // 游戏版本、加载器与 OptiFine 一律取实例当前组件，不能沿用下载页里临时选择的版本。
    if (includeKeepCurrent && !result.isEmpty()) {
        const QString currentLoader = canonicalLoader(plan.loader);
        const Selection current{plan.minecraft, currentLoader,
            currentLoader == QStringLiteral("none") ? QString()
                : normalizeLoaderVersion(currentLoader, plan.minecraft, plan.loaderVersion),
            plan.optiFine};
        const bool differs = current.minecraft != sel.minecraft || !sameSelection(current, sel);
        bool duplicate = false;
        for (const auto &existing : result) {
            if (existing.selection.minecraft == current.minecraft && sameSelection(existing.selection, current)) {
                duplicate = true;
                break;
            }
        }
        const bool currentInstallable = !(components::hasCoreChange(plan) && currentLoader != QStringLiteral("none")
            && loaderNeedsBootstrap(currentLoader, plan.minecraft));
        StateText ignored;
        if (differs && !duplicate && currentInstallable && !current.minecraft.isEmpty()
            && !selectionConflicts(plan, current, catalog, &ignored)) {
            components::Plan currentPlan = plan;
            currentPlan.loader = currentLoader;
            currentPlan.loaderVersion = current.loaderVersion;
            Alternative alt;
            alt.title = StateText::dynamicText([currentPlan] {
                return i18n::message("components.alternative.keep_current_title", {describePlan(currentPlan)}).render();
            });
            alt.description = StateText::dynamicText([currentPlan] {
                return i18n::message("components.alternative.keep_current_description", {describePlan(currentPlan)}).render();
            });
            alt.identity = QStringLiteral("keep|") + current.minecraft + QLatin1Char('|') + currentLoader + QLatin1Char('|') + current.optiFine;
            alt.selection = current;
            alt.keepCurrent = true;
            result << alt;
        }
    }
    return result;
}

// 解析并导入安装结果中的受管 OptiFine 组合模组（Forge/NeoForge 组合）：校验来源文件、
// 文件名与安装器已核对的 SHA1/大小后导入实例缓存（内容寻址）；结果没有给出新来源时，
// 仅复用本实例缓存里已有的同构建受管模组。失败时写入 error，且不写实例缓存、不改 mods/。
bool resolveManagedOptiFineMod(const QString &instanceDirectory, const components::Plan &plan,
                               const InstallResult &result, const QString &minecraft,
                               const QString &optiFine, QString *fileName, QString *hash,
                               QString *error)
{
    if (fileName) fileName->clear();
    if (hash) hash->clear();
    if (error) error->clear();
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    const QString expectedName = optiFineModFileName(minecraft, optiFine);
    const QString source = result.optiFineModSource;
    QString wantedName = result.optiFineModFileName.trimmed();
    QString resolvedHash;
    if (source.size() > 0) {
        // 安装结果给出了新来源：它必须是普通文件、文件名与所选构建一致，
        // 且与安装器核对过的 SHA1/大小相符，才允许导入实例缓存。
        const QFileInfo sourceInfo(source);
        if (!sourceInfo.isFile() || sourceInfo.isSymLink())
            return fail(componentText("components.error.managed_optifine_invalid_file").arg(source));
        if (wantedName.size() == 0) wantedName = sourceInfo.fileName();
        if (!safeFileName(wantedName) || wantedName != expectedName)
            return fail(componentText("components.error.managed_optifine_bad_name")
                            .arg(expectedName, wantedName.size() > 0 ? wantedName : componentText("components.common.empty")));
        if (sourceInfo.fileName() != expectedName)
            return fail(componentText("components.error.managed_optifine_source_mismatch")
                            .arg(sourceInfo.fileName(), expectedName));
        const QString knownSha1 = result.optiFinePackageSha1.trimmed();
        const qint64 knownBytes = result.optiFinePackageBytes;
        if (knownSha1.size() != 40 || knownBytes <= 0 || !fileMatches(source, knownSha1, knownBytes))
            return fail(componentText("components.error.managed_optifine_content_mismatch"));
        QString importError;
        if (!components::importArtifact(instanceDirectory, source, &resolvedHash, &importError))
            return fail(importError.isEmpty()
                            ? componentText("components.error.managed_optifine_cache_failed_unknown")
                            : componentText("components.error.managed_optifine_cache_failed").arg(importError));
        if (resolvedHash.size() != 64)
            return fail(componentText("components.error.managed_optifine_missing_sha256"));
    } else {
        // 结果没有给出新的受管模组：仅当实例缓存里已有同一构建的受管模组时才可复用。
        if (plan.optiFineMod.size() > 0 && safeFileName(plan.optiFineMod)
            && plan.optiFineMod == expectedName && plan.optiFineHash.size() > 0
            && QFileInfo(components::artifactPath(instanceDirectory, plan.optiFineHash)).isFile()) {
            resolvedHash = plan.optiFineHash;
            wantedName = plan.optiFineMod;
        }
    }
    if (resolvedHash.size() == 0 || !safeFileName(wantedName) || wantedName != expectedName)
        return fail(componentText("components.error.managed_optifine_unavailable").arg(expectedName));
    if (fileName) *fileName = wantedName;
    if (hash) *hash = resolvedHash;
    return true;
}

} // namespace componentmanager_detail

// ============================================================================
// 安装会话：选择、预选、应用、取消与结束
// ============================================================================

Selection ComponentManager::Private::planSelection(const components::Plan &plan) const
{
    Selection s;
    s.minecraft = plan.minecraft;
    s.loader = canonicalLoader(plan.loader);
    s.loaderVersion = s.loader == QStringLiteral("none") ? QString() : plan.loaderVersion;
    s.optiFine = plan.optiFine;
    return s;
}

Selection ComponentManager::Private::currentSelection() const
{
    Selection s;
    if (!installer) return s;
    s.minecraft = installer->selectedVersionId();
    const auto loader = installer->loaderSelection();
    s.loader = loader.kind == LoaderKind::None ? QStringLiteral("none") : loaderKindKey(loader.kind);
    s.loaderVersion = s.loader == QStringLiteral("none")
        ? QString() : normalizeLoaderVersion(s.loader, s.minecraft, loader.build);
    const auto optiFine = installer->optiFineSelection();
    s.optiFine = optiFine.enabled ? optiFine.build : QString();
    return s;
}

void ComponentManager::Private::releaseSession(bool keepStatus)
{
    const QString owner = session.id;
    const bool hadActive = !activeId.isEmpty();
    noteActor(owner);
    session = Session{};
    setActiveId(QString());
    // 只释放本次会话自己的冲突状态；其他实例（例如未打开面板时触发冲突的甲）的候选与所有者保留。
    clearConflictFor(owner);
    if (hadActive && !keepStatus) setStatus(componentText("components.status.session_closed"));
}

// 新会话按实例组件预选前清理共享安装器里上一次遗留的 OptiFine 选择/本地包：
// 不启用 OptiFine 的实例必须完全按自己的组件预选，不能沿用其他实例留下的构建与包路径；
// 启用 OptiFine 的实例若上一次使用安装器的是另一个实例，也先清掉对方的本地包，只保留自己的构建选择。
void ComponentManager::Private::prepareOptiFineForSession(const components::Plan &plan, bool foreignOwner)
{
    if (!installer) return;
    const bool wantOptiFine = !plan.optiFine.isEmpty();
    const auto current = installer->optiFineSelection();
    if (!wantOptiFine) {
        if (current.enabled && !installer->selectOptiFine(QString())) return;
        if (!current.packagePath.isEmpty()) installer->clearOptiFinePackage();
        return;
    }
    if (foreignOwner && !current.packagePath.isEmpty()) installer->clearOptiFinePackage();
}

void ComponentManager::Private::onInstallerChanged()
{
    noteActor(session.id);
    if (!session.active || session.id.size() == 0 || session.installPending) return;
    if (session.autoStartInstall) {
        // 修复的自动安装要等安装器把本轮状态（版本预览、加载器/OptiFine 列表与安装可用性）更新完再判断；
        // 信号可能在可用性刷新之前发出，所以把一次或多次真实信号合并为一次排队检查，
        // 不轮询、不无条件循环，也不等待不存在的回调。
        if (session.autoStartCheckQueued) return;
        session.autoStartCheckQueued = true;
        QTimer::singleShot(0, q, [this] {
            session.autoStartCheckQueued = false;
            if (!session.active || session.installPending || !session.autoStartInstall) return;
            advanceSetup();
        });
        return;
    }
    advanceSetup();
}

bool ComponentManager::Private::beginInstall(const QString &id)
{
    if (busy) return fail(componentText("components.error.busy_open_session"));
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    if (!guardAllows(id)) return false;
    if (!installer) return fail(componentText("components.error.no_installer_install"));
    if (session.active && session.id != id)
        return fail(componentText("components.error.other_session_busy_open"));
    // 区分“活动安装面板”(activeId) 与“上一次使用共享安装器的实例”(preselectOwnerId)：
    // 上一个会话关闭后才能判断本次预选是否在复用别人的 OptiFine 残留。
    const QString previousOwner = session.active ? session.id : preselectOwnerId;
    const bool foreignOwner = !previousOwner.isEmpty() && previousOwner != id;
    session = Session{};
    session.active = true;
    session.id = id;
    session.plan = plan;
    session.targetVersion = plan.minecraft;
    preselectOwnerId = id;
    // 只清理本实例自己的冲突；另一个实例的候选与所有者不得因本实例打开面板而消失。
    clearConflictFor(id);
    setError(StateText());
    setActiveId(id);
    setStatus(componentText("components.status.preparing_install_selection"));
    session.settingUp = true;
    prepareOptiFineForSession(plan, foreignOwner);
    session.settingUp = false;
    advanceSetup();
    return true;
}

void ComponentManager::Private::advanceSetup()
{
    if (session.active) noteActor(session.id);
    if (!session.active || session.initialSetupDone || !installer || session.settingUp) return;
    session.settingUp = true;
    for (int round = 0; round < 16; ++round) {
        if (!session.active || session.initialSetupDone) break;
        const components::Plan plan = session.plan;

        auto abortForRepair = [this]() {
            if (session.autoStartInstall || session.repair) {
                const bool release = session.releaseAfterFinish;
                session.autoStartInstall = false;
                session.repair = false;
                session.releaseAfterFinish = false;
                setBusy(false);
                // 没有安装面板的 repair 在这一步失败时也要释放 activeId（保留随后 fail() 的终态说明）；
                // 面板已打开并复用会话的 repair 保持会话，由面板退出时 endInstall 释放。
                if (release) releaseSession(true);
            }
        };

        // 1. 版本清单。
        if (!installer->catalogLoaded()) {
            if (installer->catalogLoading()) {
                session.settingUp = false;
                return;
            }
            if (!session.catalogRequested) {
                session.catalogRequested = true;
                setStatus(componentText("components.status.loading_version_catalog"));
                installer->loadCatalog();
                if (!installer->catalogLoaded() && installer->catalogLoading()) {
                    session.settingUp = false;
                    return;
                }
            }
            if (!installer->catalogLoaded()) {
                const auto detail = installer->catalogError();
                session.initialSetupDone = true;
                session.hasDeferredAlternative = false;
                abortForRepair();
                session.settingUp = false;
                fail(!detail.isEmpty()
                         ? componentText("components.error.catalog_read_failed_with_detail").arg(detail)
                         : componentText("components.error.catalog_read_failed"));
                return;
            }
        }

        // 2. 选中实例当前的游戏版本；清单里没有时说明并保持安装器现有选择。
        if (!session.targetVersion.isEmpty()
            && installer->selectedVersionId() != session.targetVersion) {
            installer->selectVersion(session.targetVersion);
        }
        if (installer->selectedVersionId() != session.targetVersion) {
            if (installer->catalogLoaded()) {
                session.initialSetupDone = true;
                session.hasDeferredAlternative = false;
                abortForRepair();
                session.settingUp = false;
                fail(componentText("components.error.catalog_missing_minecraft")
                         .arg(session.targetVersion));
                return;
            }
            session.settingUp = false;
            return;
        }

        // 3. 加载器与 OptiFine：列表没到时等待对应信号再继续。
        const QString loader = canonicalLoader(plan.loader);
        const bool optiFine = !plan.optiFine.isEmpty();
        bool deferred = false;
        QStringList notes;
        if (!session.loaderApplied) {
            if (loader != QStringLiteral("none")) {
                installer->selectLoaderFamily(loader);
                if (!plan.loaderVersion.isEmpty()) {
                    if (!installer->selectLoaderBuild(plan.loaderVersion)) notes << componentText("components.note.loader_not_in_list").arg(plan.loaderVersion);
                }
                session.loaderApplied = true;
            } else if (optiFine) {
                if (!installer->optiFineCatalog().loaded && installer->optiFineLoading()) {
                    deferred = true;
                } else {
                    if (!installer->selectLoaderFamily(QStringLiteral("optifine"))) notes << componentText("components.note.optifine_no_builds");
                    session.loaderApplied = true;
                }
            } else {
                installer->selectLoaderFamily(QStringLiteral("none"));
                session.loaderApplied = true;
            }
        }
        if (!deferred && optiFine && !session.optiFineAttempted) {
            if (!installer->optiFineCatalog().loaded && installer->optiFineLoading()) {
                deferred = true;
            } else {
                session.optiFineAttempted = true;
                if (!installer->selectOptiFine(plan.optiFine))
                    notes << componentText("components.note.optifine_not_in_list").arg(plan.optiFine);
            }
        }
        // 延迟候选需要 OptiFine：若官方下载列表仍在读取，先保留候选，等清单完成后再应用，
        // 不在主清单先到时提前消费。
        if (!deferred && session.hasDeferredAlternative
            && session.deferredAlternative.selection.optiFine.size() > 0
            && !installer->optiFineCatalog().loaded) {
            if (installer->optiFineLoading()) {
                deferred = true;
            } else {
                // 读取已结束仍不可用：明确失败并终止本次候选，不循环重试、不改安装选择、不落盘。
                const QString detail = installer->optiFineCatalog().error.trimmed();
                session.initialSetupDone = true;
                session.hasDeferredAlternative = false;
                session.settingUp = false;
                fail(detail.size() > 0
                    ? componentText("components.error.install_selection_unchanged_detail").arg(detail)
                    : componentText("components.error.optifine_catalog_unavailable"));
                return;
            }
        }
        if (!optiFine) session.optiFineAttempted = true;
        if (deferred) {
            session.settingUp = false;
            return;
        }

        if (session.hasDeferredAlternative) {
            session.initialSetupDone = true;
            setError(StateText());
            const auto alt = session.deferredAlternative;
            session.hasDeferredAlternative = false;
            applyAlternativeSelection(alt);
            session.settingUp = false;
            return;
        }
        if (session.autoStartInstall) {
            // repair 的自动安装：只有安装器按真实状态报告可安装、且当前选择与实例组件精确一致
            // （版本、加载器及其版本、OptiFine 构建）时才启动；仍在读取预览/列表时保持等待。
            const Selection current = currentSelection();
            const Selection want = planSelection(plan);
            const bool targetMatches = current.minecraft == want.minecraft && sameSelection(current, want);
            const bool ready = installer->installReady();
            if (!targetMatches || !ready) {
                const bool loading = installer->catalogLoading() || installer->previewLoading()
                    || installer->loadersLoading() || installer->optiFineLoading();
                if (loading) {
                    // 不消费 autoStartInstall、不置 initialSetupDone：等安装器的下一条真实信号再评估。
                    session.settingUp = false;
                    return;
                }
                const bool release = session.releaseAfterFinish;
                session.autoStartInstall = false;
                session.repair = false;
                session.releaseAfterFinish = false;
                session.initialSetupDone = true;
                setBusy(false);
                session.settingUp = false;
                if (!targetMatches) {
                    fail(componentText("components.error.repair_target_unconfirmed")
                             .arg(describePlan(plan)));
                } else {
                    QString detail = installer->installBlockedReason().trimmed();
                    if (detail.size() == 0) detail = installer->installError().trimmed();
                    if (detail.size() == 0) detail = installer->optiFineStatus().trimmed();
                    if (detail.size() == 0) detail = componentText("components.error.installer_not_ready_detail");
                    fail(componentText("components.error.repair_selection_not_installable").arg(detail));
                }
                // 无面板的 repair 自开会话在此失败后释放；面板已打开时保留会话供玩家调整。
                if (release) releaseSession(true);
                return;
            }
            session.autoStartInstall = false;
            session.initialSetupDone = true;
            setError(StateText());
            if (!startInstallForSelection(current, true)) {
                const bool release = session.releaseAfterFinish;
                session.repair = false;
                session.releaseAfterFinish = false;
                setBusy(false);
                if (release) releaseSession(true);
            }
            session.settingUp = false;
            return;
        }
        session.initialSetupDone = true;
        setError(StateText());
            setStatus(notes.isEmpty()
            ? StateText(i18n::message("components.status.preselect_done"))
            : StateText::dynamicText([notes] {
                  return i18n::message("components.status.preselect_notes",
                                       {i18n::message("components.status.preselect_done").render(),
                                        notes.join(i18n::text("components.common.semicolon_separator"))}).render();
              }));
        session.settingUp = false;
        return;
    }
    session.settingUp = false;
}

bool ComponentManager::Private::applyAlternativeSelection(const Alternative &alt)
{
    noteActor(session.id);
    if (!installer) return fail(componentText("components.error.no_installer_choose"));
    if (!installer->catalogLoaded() || installer->selectedVersionId().isEmpty())
        return fail(componentText("components.error.catalog_not_ready_alternative"));
    // 候选声明的游戏版本必须与安装器实际选择一致：“保留当前组件”恢复实例当前版本，
    // 其他候选使用生成候选时的游戏版本，不能沿用下载页里另选的版本。
    const QString minecraft = alt.selection.minecraft.isEmpty()
        ? installer->selectedVersionId() : alt.selection.minecraft;
    if (installer->selectedVersionId() != minecraft) {
        installer->selectVersion(minecraft);
        if (installer->selectedVersionId() != minecraft)
            return fail(componentText("components.error.catalog_missing_minecraft_candidate").arg(minecraft));
    }
    const QString loader = canonicalLoader(alt.selection.loader);
    const QString optiFine = alt.selection.optiFine;
    if (loader != QStringLiteral("none")) {
        if (!installer->selectLoaderFamily(loader))
            return fail(componentText("components.error.cannot_select_loader").arg(loaderDisplayName(loader)));
        if (!alt.selection.loaderVersion.isEmpty()
            && !installer->selectLoaderBuild(alt.selection.loaderVersion)) {
            return fail(componentText("components.error.loader_version_not_available")
                            .arg(alt.selection.loaderVersion));
        }
    } else if (!optiFine.isEmpty()) {
        if (!installer->optiFineCatalog().loaded)
            return fail(componentText("components.error.optifine_catalog_loading"));
        if (!installer->selectLoaderFamily(QStringLiteral("optifine")))
            return fail(componentText("components.error.optifine_catalog_empty"));
    } else {
        installer->selectLoaderFamily(QStringLiteral("none"));
    }
    if (!optiFine.isEmpty()) {
        if (!installer->optiFineCatalog().loaded)
            return fail(componentText("components.error.optifine_catalog_loading"));
        if (!installer->selectOptiFine(optiFine))
            return fail(componentText("components.error.optifine_not_in_list").arg(optiFine));
    } else {
        // 明确不使用 OptiFine 的候选：保留加载器时 selectLoaderFamily 不会清除旧 OptiFine，
        // 这里显式清掉旧的构建与安装包选择，避免实际仍是原来的冲突组合。
        if (installer->optiFineSelection().enabled && !installer->selectOptiFine(QString()))
            return fail(componentText("components.error.optifine_clear_selection_failed"));
        if (!installer->optiFineSelection().packagePath.isEmpty()) installer->clearOptiFinePackage();
    }
    // 应用后再次核对实际选择：标题/说明提到的游戏版本与组件必须真的被选中。
    const Selection want{minecraft, loader, alt.selection.loaderVersion, optiFine};
    const Selection actual = currentSelection();
    if (actual.minecraft != minecraft || !sameSelection(actual, want))
        return fail(componentText("components.error.installer_selection_mismatch"));
    session.initialSetupDone = true;
    session.loaderApplied = true;
    session.optiFineAttempted = true;
    setError(StateText());
    clearConflictFor(session.id);
    if (alt.keepCurrent) {
        setStatus(componentText("components.status.keep_current_selected").arg(alt.title));
    } else {
        setStatus(componentText("components.status.alternative_selected").arg(alt.title));
    }
    return true;
}

bool ComponentManager::Private::chooseAlternative(const QString &id, int index)
{
    noteActor(id);
    if (busy) return fail(componentText("components.error.busy_choose_alternative"));
    if (!guardAllows(id)) return false;
    if (!installer) return fail(componentText("components.error.no_installer_choose"));
    if (!activeId.isEmpty() && activeId != id)
        return fail(componentText("components.error.other_session_busy_choose"));
    // 候选属于触发冲突的实例：另一个实例不能借用这些候选（即使当前没有活动安装面板）。
    if (!isConflictOwner(id))
        return fail(componentText("components.error.no_alternatives_for_instance"));
    if (index < 0 || index >= alternativeOps.size())
        return fail(componentText("components.error.alternative_not_found"));
    const Alternative alt = alternativeOps.at(index);
    if (activeId.isEmpty()) {
        if (!beginInstall(id)) return false;
    }
    // 候选需要 OptiFine 时，官方下载列表可能还在随版本选择异步读取（主清单也可能已先加载完成）：
    // 与主清单未就绪一样先保留为延迟候选，等真正加载完成再应用；首次确认即生效。
    const bool needsOptiFine = alt.selection.optiFine.size() > 0;
    const bool waitingCatalog = !installer->catalogLoaded();
    const bool waitingOptiFine = needsOptiFine && !installer->optiFineCatalog().loaded
        && installer->optiFineLoading();
    if (waitingCatalog || waitingOptiFine) {
        session.hasDeferredAlternative = true;
        session.deferredAlternative = alt;
        // 主清单已加载时 beginInstall 内的预选可能已经结束；重新等待候选时让预选继续。
        session.initialSetupDone = false;
        setError(StateText());
        setStatus(waitingCatalog
            ? componentText("components.status.awaiting_catalog_for_alternative").arg(alt.title)
            : componentText("components.status.awaiting_optifine_for_alternative").arg(alt.title));
        advanceSetup();
        if (session.hasDeferredAlternative) return true;
        if (session.initialSetupDone && error.isEmpty()) return true;
        return error.isEmpty();
    }
    if (needsOptiFine && !installer->optiFineCatalog().loaded) {
        // 主清单已就绪但 OptiFine 下载列表读取已失败结束：不进入 applyAlternativeSelection（避免先改一半选择），
        // 明确失败一次；不循环重试、不落盘。
        const QString detail = installer->optiFineCatalog().error.trimmed();
        return fail(detail.size() > 0
            ? componentText("components.error.install_selection_unchanged_detail").arg(detail)
            : componentText("components.error.optifine_catalog_unavailable"));
    }
    return applyAlternativeSelection(alt);
}

bool ComponentManager::Private::offerAlternatives(const QString &id)
{
    noteActor(id);
    if (busy) return fail(componentText("components.error.busy_offer_alternatives"));
    if (!guardAllows(id)) return false;
    if (!activeId.isEmpty() && activeId != id)
        return fail(componentText("components.error.other_session_busy_offer"));
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    Selection pending = planSelection(plan);
    // 未打开安装面板的冲突（conflictPending）只属于触发它的实例；不能拿甲的待处理冲突为乙算候选。
    if (hasConflictPending && conflictOwnerId == id) {
        pending = conflictPending;
    } else if (session.active && session.id == id && session.initialSetupDone && installer && installer->catalogLoaded()) {
        pending = currentSelection();
    }
    const OptiFineCatalog *catalog = installer && installer->optiFineCatalog().loaded
        ? &installer->optiFineCatalog() : nullptr;
    StateText reason;
    if (!selectionConflicts(plan, pending, catalog, &reason)) {
        setError(StateText());
        const bool otherConflict = !conflictOwnerId.isEmpty() && conflictOwnerId != id;
        clearConflictFor(id);
        // 另一个实例的冲突状态仍在时，本实例的空结果不覆盖它面向玩家的说明。
        if (!otherConflict) setStatus(componentText("components.status.no_conflict"));
        return false;
    }
    const auto candidates = candidatesFor(plan, pending, catalog, false);
    setError(reason);
    if (candidates.isEmpty()) {
        clearConflictFor(id);
        setStatus(componentText("components.conflict.retained").arg(reason));
        return false;
    }
    setConflictFor(id, pending, reason, candidates);
    setStatus(componentText("components.conflict.choose_or_keep_generic"));
    return true;
}

bool ComponentManager::Private::startInstallForSelection(const Selection &targetInput, bool forceDownload)
{
    noteActor(session.id);
    if (!installer) return fail(componentText("components.error.no_installer_install"));
    const QString id = session.id;
    if (id.isEmpty()) return fail(componentText("components.error.invalid_install_session"));
    Selection target = targetInput;
    target.loader = canonicalLoader(target.loader);
    target.loaderVersion = target.loader == QStringLiteral("none") ? QString()
        : normalizeLoaderVersion(target.loader, target.minecraft, target.loaderVersion);
    if (target.minecraft.isEmpty()) return fail(componentText("components.error.choose_minecraft_version"));
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    const OptiFineCatalog *catalog = installer->optiFineCatalog().loaded ? &installer->optiFineCatalog() : nullptr;

    // 1. 选择校验：冲突先说明原因，给出有依据的候选；没有候选则保留现状。
    StateText reason;
    if (selectionConflicts(plan, target, catalog, &reason)) {
        const auto candidates = candidatesFor(plan, target, catalog, true);
        // 安装会话内冲突：候选属于本会话实例，但不置 conflictPending（待处理选择仍以安装器当前选择为准）。
        setSessionConflictFor(id, target, reason, candidates);
        if (!candidates.isEmpty()) {
            setStatus(componentText("components.conflict.choose_or_keep_not_installed").arg(reason));
        } else {
            setStatus(componentText("components.conflict.retained_not_installed").arg(reason));
        }
        return false;
    }
    clearConflictFor(id);
    if (forceDownload && effectiveBootstrap(plan, profiles) && components::hasCoreChange(plan)) {
        return fail(componentText("components.error.bootstrap_repair_blocked"));
    }

    // 2. 与所选组件相同的已安装 profile：直接复用，不下载。
    if (!forceDownload) {
        bool needInstall = false;
        components::Plan next = plan;
        next.minecraft = target.minecraft;
        if (target.minecraft != plan.minecraft) {
            // 与 localVersion（采用本机已安装版本）一致：不同游戏版本的原生 LWJGL 代际不保证相同，
            // 不沿用旧版本的 LWJGL 覆盖。
            next.lwjgl.clear();
        }
        next.loader = target.loader;
        next.loaderVersion = target.loaderVersion;
        next.optiFine = target.optiFine;
        next.disabledLoader.clear();
        next.disabledLoaderVersion.clear();
        next.disabledOptiFine.clear();
        next.optiFineMod.clear();
        next.optiFineHash.clear();
        QString dir;
        QString optiMod;
        QString optiHash;
        if (target.loader != QStringLiteral("none")) {
            const Profile *lp = findLoaderProfile(profiles, target.minecraft, target.loader, target.loaderVersion);
            if (!lp) {
                needInstall = true;
            } else {
                dir = lp->directory;
                if (!target.optiFine.isEmpty()) {
                    // Forge/NeoForge 组合：需要受管的官方组合模组；仅可复用此前可信且与本实例缓存一致的受管模组。
                    const QString expectedName = optiFineModFileName(target.minecraft, target.optiFine);
                    const bool reusable = !plan.optiFineMod.isEmpty() && safeFileName(plan.optiFineMod)
                        && plan.optiFineMod == expectedName && !plan.optiFineHash.isEmpty()
                        && QFileInfo(components::artifactPath(instance.directory, plan.optiFineHash)).isFile();
                    if (reusable) {
                        optiMod = plan.optiFineMod;
                        optiHash = plan.optiFineHash;
                    } else {
                        needInstall = true;
                    }
                }
            }
        } else if (!target.optiFine.isEmpty()) {
            const Profile *of = findOptiFineProfile(profiles, target.minecraft, target.optiFine);
            if (!of) needInstall = true; else dir = of->directory;
        } else {
            const Profile *vanilla = findVanillaProfile(profiles, target.minecraft);
            if (!vanilla) needInstall = true; else dir = vanilla->directory;
        }
        if (!needInstall) {
            Profile effective;
            if (dir.isEmpty() || !QFileInfo(dir).isDir() || !inspectProfile(dir, &effective)) {
                needInstall = true;
            } else if (effective.baseId != target.minecraft) {
                needInstall = true;
            } else {
                next.versionDirectory = dir;
                if (effective.bootstrap && components::hasCoreChange(next)) {
                    const auto candidates = candidatesFor(plan, target, catalog, true);
                    const StateText text = componentText("components.error.bootstrap_cannot_enable_core_for_loader")
                                               .arg(loaderLabel(target.loader, target.loaderVersion));
                    setSessionConflictFor(id, target, text, candidates);
                    if (!candidates.isEmpty()) {
                        setStatus(componentText("components.conflict.not_changed").arg(text));
                    } else {
                        setStatus(componentText("components.conflict.retained").arg(text));
                    }
                    return false;
                }
                if (target.loader != QStringLiteral("none") && !target.optiFine.isEmpty()) {
                    next.optiFineMod = optiMod;
                    next.optiFineHash = optiHash;
                } else {
                    next.optiFineMod.clear();
                    next.optiFineHash.clear();
                }
                if (next == plan) {
                    setError(StateText());
                    setStatus(componentText("components.status.selection_unchanged"));
                    return true;
                }
                QString storeError;
                if (!storePtr()->applyComponents(id, next, &storeError)) {
                    const auto detail = !storeError.isEmpty() ? storeError : componentText("components.error.save_index_failed");
                    return fail(componentText("components.error.save_components_failed").arg(detail));
                }
                setError(StateText());
                setStatus(componentText("components.status.components_switched").arg(describePlan(next)));
                q->changed(id);
                return true;
            }
        }
    }

    // 3. 需要下载：通过安装器完成安装，installFinished 后再检查并切换。
    if (installer->installing()) return fail(componentText("components.error.installer_busy"));
    if (!installer->installReady()) {
        QString detail = installer->installBlockedReason().trimmed();
        if (detail.isEmpty()) detail = installer->installError().trimmed();
        if (detail.isEmpty()) detail = installer->optiFineStatus().trimmed();
        if (detail.isEmpty()) detail = componentText("components.error.installer_not_ready_detail");
        return fail(componentText("components.error.selection_not_installable").arg(detail));
    }
    session.target = target;
    session.installPending = true;
    session.loaderApplied = true;
    session.optiFineAttempted = true;
    if (!installer->install()) {
        session.installPending = false;
        QString detail = installer->installBlockedReason().trimmed();
        if (detail.isEmpty()) detail = installer->installError().trimmed();
        if (detail.isEmpty()) detail = componentText("components.error.installer_did_not_start");
        return fail(componentText("components.error.install_start_failed").arg(detail));
    }
    setBusy(true);
    setError(StateText());
    QString what = QStringLiteral("Minecraft ") + target.minecraft;
    if (target.loader != QStringLiteral("none")) what += QStringLiteral(" · ") + loaderLabel(target.loader, target.loaderVersion);
    if (!target.optiFine.isEmpty()) what += QStringLiteral(" · OptiFine ") + target.optiFine;
    setStatus(componentText("components.status.installing").arg(what));
    return true;
}

bool ComponentManager::Private::applyInstallResult()
{
    const QString id = session.id;
    noteActor(id);
    if (!installer) return fail(componentText("components.error.no_installer"));
    if (!guardAllows(id)) return false;
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    const InstallResult result = installer->lastInstallResult();
    const Selection target = session.target;
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);

    components::Plan next = plan;
    next.minecraft = target.minecraft.isEmpty() ? plan.minecraft : target.minecraft;
    if (next.minecraft != plan.minecraft) {
        // 与 localVersion（采用本机已安装版本）一致：不同游戏版本的原生 LWJGL 代际不保证相同，
        // 不沿用旧版本的 LWJGL 覆盖。
        next.lwjgl.clear();
    }
    next.loader = canonicalLoader(target.loader);
    next.loaderVersion = next.loader == QStringLiteral("none") ? QString()
        : normalizeLoaderVersion(next.loader, next.minecraft, target.loaderVersion);
    next.optiFine = target.optiFine;
    next.disabledLoader.clear();
    next.disabledLoaderVersion.clear();
    next.disabledOptiFine.clear();
    next.optiFineMod.clear();
    next.optiFineHash.clear();

    auto cleanDir = [](const QString &path) {
        if (path.isEmpty() || !QFileInfo(path).isDir()) return QString();
        return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    };
    QString dir;
    if (next.loader != QStringLiteral("none")) {
        dir = cleanDir(result.versionDirectory);
        if (dir.isEmpty()) {
            if (const Profile *lp = findLoaderProfile(profiles, next.minecraft, next.loader, next.loaderVersion))
                dir = lp->directory;
        }
    } else if (!next.optiFine.isEmpty()) {
        dir = cleanDir(result.optiFineVersionDirectory);
        if (dir.isEmpty()) dir = cleanDir(result.versionDirectory);
        if (dir.isEmpty()) {
            if (const Profile *of = findOptiFineProfile(profiles, next.minecraft, next.optiFine))
                dir = of->directory;
        }
    } else {
        dir = cleanDir(result.versionDirectory);
        if (dir.isEmpty()) {
            if (const Profile *vanilla = findVanillaProfile(profiles, next.minecraft))
                dir = vanilla->directory;
        }
    }
    if (dir.isEmpty()) return fail(componentText("components.error.install_no_version_dir"));
    Profile effective;
    if (!inspectProfile(dir, &effective))
        return fail(componentText("components.error.install_product_invalid").arg(dir));
    if (effective.baseId != next.minecraft)
        return fail(componentText("components.error.install_product_version_mismatch")
                        .arg(effective.baseId, next.minecraft));
    next.versionDirectory = dir;

    // 组合 OptiFine 的受管模组：先校验并导入实例缓存（内容寻址），再把纯文件名与 SHA256 交给 store 放置。
    if (!next.optiFine.isEmpty() && next.loader != QStringLiteral("none")) {
        QString fileName;
        QString hash;
        QString modError;
        if (!resolveManagedOptiFineMod(instance.directory, plan, result, next.minecraft, next.optiFine,
                                       &fileName, &hash, &modError))
            return fail(componentText("components.error.install_failed_instance_unchanged").arg(modError));
        next.optiFineMod = fileName;
        next.optiFineHash = hash;
    }

    // 修复只补齐/校验组件文件，不改变实例已选的 Java；普通安装才采用安装结果给出的运行时。
    if (!session.repair && !result.java.executable.isEmpty()) next.javaExecutable = result.java.executable;

    // 应用前再次核对：启动方式与补丁、OptiFine 组合的兼容依据。
    if (effective.bootstrap && components::hasCoreChange(next))
        return fail(componentText("components.error.bootstrap_install_not_applied"));
    if (!next.optiFine.isEmpty() && next.loader != QStringLiteral("none")) {
        const OptiFineCatalog *catalog = installer->optiFineCatalog().loaded ? &installer->optiFineCatalog() : nullptr;
        const OptiFineBuild *entry = catalog && catalog->gameVersion == next.minecraft ? catalog->build(next.optiFine) : nullptr;
        const OptiFineBuild build = entry ? *entry : optiFineBuild(next.minecraft, next.optiFine, next.optiFine.contains(QStringLiteral("_pre")));
        const auto compat = evaluateOptiFineCombination(next.minecraft, next.loader, next.loaderVersion, build, catalog);
        if (!compat.installable()) {
            QString reason = !compat.reason.isEmpty() ? compat.reason : compat.summary;
            if (reason.isEmpty()) reason = componentText("components.error.install_compat_check_failed");
            return fail(componentText("components.error.install_not_applied_reason").arg(reason));
        }
    }

    QString storeError;
    if (!storePtr()->applyComponents(id, next, &storeError)) {
        const auto detail = !storeError.isEmpty() ? storeError : componentText("components.error.save_index_failed");
        return fail(componentText("components.error.install_apply_failed").arg(detail));
    }
    setError(StateText());
    setStatus(session.repair ? componentText("components.status.repair_applied").arg(describePlan(next))
                             : componentText("components.status.components_applied").arg(describePlan(next)));
    session.repair = false;
    return true;
}

void ComponentManager::Private::onInstallFinished(bool ok)
{
    if (!session.installPending) return;
    session.installPending = false;
    const QString id = session.id;
    noteActor(id);
    const bool release = session.releaseAfterFinish;
    session.releaseAfterFinish = false;
    const InstallResult result = installer ? installer->lastInstallResult() : InstallResult{};
    if (result.cancelled) {
        setBusy(false);
        setError(StateText());
        setStatus(componentText("components.status.install_cancelled"));
        q->cancelled();
        q->changed(id);
        if (release) releaseSession(true);
        return;
    }
    if (!ok || !result.ok) {
        setBusy(false);
        QString detail;
        if (installer) {
            detail = installer->installError().trimmed();
            if (detail.isEmpty()) detail = installer->installStatusText().trimmed();
        }
        fail(componentText("components.error.install_failed")
                 .arg(detail.isEmpty() ? componentText("components.common.installer_no_reason") : detail));
        q->changed(id);
        if (release) releaseSession(true);
        return;
    }
    applyInstallResult();
    setBusy(false);
    q->changed(id);
    if (release) releaseSession(true);
}

bool ComponentManager::Private::repair(const QString &id)
{
    noteActor(id);
    if (!installer) return fail(componentText("components.error.no_installer_repair"));
    GameInstance instance;
    components::Plan plan;
    StateText loadError;
    if (!loadInstance(id, &instance, &plan, &loadError)) return fail(loadError);
    if (!session.active || session.id != id) {
        if (!guardAllows(id)) return false;
    }
    if (session.active && session.id != id)
        return fail(componentText("components.error.other_session_using_installer"));
    const QString gameRoot = gameRootFor(instance, plan);
    const QList<Profile> profiles = scanProfiles(gameRoot);
    if (effectiveBootstrap(plan, profiles) && components::hasCoreChange(plan))
        return fail(componentText("components.error.bootstrap_repair_blocked"));
    const bool reusingPanelSession = session.active && session.id == id;
    const QString previousOwner = reusingPanelSession ? id : preselectOwnerId;
    const bool foreignOwner = !reusingPanelSession && !previousOwner.isEmpty() && previousOwner != id;
    if (!reusingPanelSession) {
        session = Session{};
        session.active = true;
        session.id = id;
        preselectOwnerId = id;
        setActiveId(id);
        // 没有安装面板的 repair 自己开启会话：终态（成功/失败/取消/准备失败）后由控制器释放 activeId
        // 并保留终态说明；若安装面板已通过 beginInstall 打开（复用其会话），则由面板 endInstall 释放。
        session.releaseAfterFinish = true;
    } else if (session.installPending) {
        return fail(componentText("components.error.busy_wait_done"));
    }
    session.plan = plan;
    session.targetVersion = plan.minecraft;
    session.initialSetupDone = false;
    session.settingUp = false;
    session.catalogRequested = false;
    session.loaderApplied = false;
    session.optiFineAttempted = false;
    session.repair = true;
    session.autoStartInstall = true;
    session.hasDeferredAlternative = false;
    clearConflictFor(id);
    setError(StateText());
    setBusy(true);
    setStatus(componentText("components.status.repair_preparing"));
    if (!reusingPanelSession) {
        // 无面板的修复同样是一次新的预选：清理其他实例遗留的 OptiFine 构建/本地包，但不动本实例的加载器选择。
        session.settingUp = true;
        prepareOptiFineForSession(plan, foreignOwner);
        session.settingUp = false;
    }
    advanceSetup();
    return busy;
}

// ============================================================================
// QML 入口
// ============================================================================

bool ComponentManager::beginInstall(const QString &id)
{
    d->noteActor(id);
    return d->beginInstall(id);
}

bool ComponentManager::applyInstall(const QString &id)
{
    d->noteActor(id);
    if (d->busy) return d->fail(componentText("components.error.busy_apply_install"));
    if (d->activeId != id || id.isEmpty())
        return d->fail(componentText("components.error.no_open_install_session"));
    if (!d->guardAllows(id)) return false;
    if (!d->installer) return d->fail(componentText("components.error.no_installer_install"));
    if (!d->session.active || d->session.id != id)
        return d->fail(componentText("components.error.install_session_expired"));
    if (!d->session.initialSetupDone) {
        d->advanceSetup();
        if (!d->session.initialSetupDone)
            return d->fail(componentText("components.error.loading_wait_install"));
    }
    const Selection sel = d->currentSelection();
    if (sel.minecraft.isEmpty()) return d->fail(componentText("components.error.choose_minecraft_version"));
    return d->startInstallForSelection(sel, false);
}

bool ComponentManager::offerAlternatives(const QString &id)
{
    d->noteActor(id);
    return d->offerAlternatives(id);
}

bool ComponentManager::chooseAlternative(const QString &id, int index)
{
    d->noteActor(id);
    return d->chooseAlternative(id, index);
}

void ComponentManager::endInstall(const QString &id)
{
    if (d->activeId.isEmpty() || d->activeId != id) return;
    d->noteActor(id);
    if (d->busy) {
        if (d->session.installPending) {
            d->session.releaseAfterFinish = true;
            if (d->installer && d->installer->installing()) d->installer->cancel();
            d->setStatus(componentText("components.status.cancelling_and_closing"));
            return;
        }
        // 修复准备阶段尚未开始下载：直接终止并释放。
        d->session.autoStartInstall = false;
        d->session.repair = false;
        d->setBusy(false);
        d->releaseSession();
        return;
    }
    d->releaseSession();
}

void ComponentManager::cancel()
{
    d->noteActor(d->session.id);
    if (!d->busy) {
        d->setStatus(componentText("components.status.no_active_install"));
        return;
    }
    if (d->session.installPending) {
        if (d->installer && d->installer->installing()) d->installer->cancel();
        d->setStatus(componentText("components.status.cancelling_install"));
        return;
    }
    const bool release = d->session.releaseAfterFinish;
    d->session.autoStartInstall = false;
    d->session.repair = false;
    d->session.releaseAfterFinish = false;
    d->setBusy(false);
    d->setStatus(componentText("components.status.repair_prepare_cancelled"));
    // 无面板的 repair 在准备阶段取消也要释放 activeId，保留上面的终态说明；面板已打开时保留会话。
    if (release) d->releaseSession(true);
}