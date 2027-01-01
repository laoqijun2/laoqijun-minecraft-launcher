#include "optifinecompat.h"

#include "i18n.h"

#include <QSet>
#include <QUrl>
#include <QVersionNumber>

namespace {

struct KnownLoaderPair {
    const char *gameVersion;
    const char *optiFineBuild;
    const char *loaderKind;
    const char *loaderBuild;
    const char *quote;       // publisher wording
    const char *changelogFile;
};

// 发布方兼容信息摘录：OptiFine 官方下载页每个发行版的 Forge 配套版本，以及官方
// 更新日志里的兼容/冲突原文。界面目录每次从官方下载页刷新；这里保留已核对的
// 1.20.1 组合，供离线手动接续时仍按真实依据判定，不把未知组合当成兼容。
const KnownLoaderPair kKnownPairs[] = {
    {"1.20.1", "HD_U_I6", "forge", "47.2.18", "compatible with Forge 47.2.18",
     "OptiFine_1.20.1_HD_U_I6.jar"},
    {"1.20.1", "HD_U_I6", "neoforge", "47.1.56", "compatible with NeoForge 47.1.56",
     "OptiFine_1.20.1_HD_U_I6.jar"},
    {"1.20.1", "HD_U_I5", "forge", "47.0.35", "compatible with Forge 47.0.35",
     "OptiFine_1.20.1_HD_U_I5.jar"},
};

// 官方更新日志明确写有 not compatible with Forge 的发行版。
struct KnownForgeIncompatibility {
    const char *gameVersion;
    const char *optiFineBuild;
    const char *quote;
    const char *changelogFile;
};

const KnownForgeIncompatibility kNotCompatibleWithForge[] = {
    {"1.20.2", "HD_U_I7_pre1", "updated to 1.20.2 - not compatible with Forge",
     "preview_OptiFine_1.20.2_HD_U_I7_pre1.jar"},
    // 以下条目均来自 OptiFine 官方更新日志（2026-12-22 抓取核对）中对应构建的
    // “not compatible with Forge” 原文；I5 的条目在 1.20.1 I5 页面的历史记录里。
    {"1.20", "HD_U_I5_pre3", "updated to 1.20 - not compatible with Forge",
     "OptiFine_1.20.1_HD_U_I5.jar"},
    {"1.17.1", "HD_U_G9", "updated to 1.17.1 - not compatible with Forge",
     "OptiFine_1.17.1_HD_U_G9.jar"},
    {"1.17", "HD_U_G9_pre26", "updated to 1.17 - not compatible with Forge",
     "preview_OptiFine_1.17_HD_U_G9_pre26.jar"},
    {"1.14.4", "HD_U_F2", "updated to 1.14.4 - not compatible with Forge",
     "OptiFine_1.14.4_HD_U_F2.jar"},
    {"1.14.3", "HD_U_F1", "updated to 1.14.3 - not compatible with Forge",
     "OptiFine_1.14.3_HD_U_F1.jar"},
};

QString normalizeLoaderKind(const QString &kind)
{
    const auto value = kind.trimmed().toLower();
    if (value == QStringLiteral("none") || value == QStringLiteral("vanilla"))
        return {};
    return value;
}

QString normalizeForgeBuild(const QString &gameVersion, const QString &build)
{
    auto value = build.trimmed();
    const auto prefix = gameVersion.trimmed() + QLatin1Char('-');
    if (value.startsWith(prefix)) value = value.mid(prefix.size());
    return value;
}

bool forgeBuildEquals(const QString &gameVersion, const QString &a, const QString &b)
{
    const auto left = normalizeForgeBuild(gameVersion, a);
    const auto right = normalizeForgeBuild(gameVersion, b);
    return !left.isEmpty() && left == right;
}

bool forgeBuildAbove(const QString &gameVersion, const QString &build, const QString &limit)
{
    const auto left = QVersionNumber::fromString(normalizeForgeBuild(gameVersion, build));
    const auto right = QVersionNumber::fromString(limit);
    return !left.isNull() && !right.isNull() && left > right;
}

QString changelogUrl(const QString &fileName)
{
    return QStringLiteral("https://optifine.net/changelog?f=") + fileName;
}

// Signal/display names on the official page already start with "OptiFine"
// (e.g. "OptiFine HD U I6"); strip it so callers can say "OptiFine <name>".
QString displayName(const OptiFineBuild &build)
{
    auto name = build.displayName.trimmed();
    if (name.startsWith(QStringLiteral("OptiFine "), Qt::CaseInsensitive))
        name = name.mid(QStringLiteral("OptiFine ").size()).trimmed();
    return name.isEmpty() ? build.build : name;
}

QString knownForgeVersion(const OptiFineBuild &build)
{
    if (!build.forgeVersion.trimmed().isEmpty()) return build.forgeVersion.trimmed();
    for (const auto &pair : kKnownPairs) {
        if (pair.gameVersion == build.gameVersion && pair.optiFineBuild == build.build
            && QLatin1String(pair.loaderKind) == QStringLiteral("forge"))
            return QString::fromLatin1(pair.loaderBuild);
    }
    return {};
}

QString knownNeoForgeVersion(const OptiFineBuild &build, QString *quote = nullptr,
                             QString *changelogFile = nullptr)
{
    for (const auto &pair : kKnownPairs) {
        if (pair.gameVersion == build.gameVersion && pair.optiFineBuild == build.build
            && QLatin1String(pair.loaderKind) == QStringLiteral("neoforge")) {
            if (quote) *quote = QString::fromLatin1(pair.quote);
            if (changelogFile) *changelogFile = QString::fromLatin1(pair.changelogFile);
            return QString::fromLatin1(pair.loaderBuild);
        }
    }
    return {};
}

void appendUnique(QStringList *list, const QString &value)
{
    if (value.isEmpty() || list->contains(value)) return;
    list->append(value);
}

QString forgePairText(const QString &forgeBuild, const OptiFineBuild &build)
{
    return i18n::text("opti.compat.pair.forge_downloads")
        .arg(normalizeForgeBuild(build.gameVersion, forgeBuild), displayName(build));
}

// 改选到文档记载的 Forge 组合：当前 Forge 构建有配套 OptiFine 就保留 Forge 改选
// OptiFine；否则给所选 OptiFine 的官方配套 Forge。
QStringList forgeAlternatives(const OptiFineCatalog *catalog, const QString &gameVersion,
                              const QString &loaderKind, const QString &loaderBuild,
                              const OptiFineBuild &build)
{
    QStringList out;
    const auto currentForge = normalizeForgeBuild(gameVersion, loaderBuild);
    if (loaderKind == QStringLiteral("forge") && !currentForge.isEmpty()) {
        // 当前 Forge 构建有文档记载的配套 OptiFine：优先保留 Forge，改选 OptiFine。
        for (const auto &pair : kKnownPairs) {
            if (QLatin1String(pair.loaderKind) != QStringLiteral("forge")) continue;
            if (build.gameVersion != QLatin1String(pair.gameVersion)) continue;
            if (build.build == QLatin1String(pair.optiFineBuild)) continue;
            if (!forgeBuildEquals(gameVersion, pair.loaderBuild, currentForge)) continue;
            const auto other = optiFineBuild(build.gameVersion, QString::fromLatin1(pair.optiFineBuild));
            if (other.isValid()) appendUnique(&out, forgePairText(currentForge, other));
        }
        if (catalog) {
            for (const auto &other : catalog->builds) {
                if (other.build == build.build) continue;
                if (forgeBuildEquals(gameVersion, other.forgeVersion, currentForge))
                    appendUnique(&out, forgePairText(currentForge, other));
            }
        }
    }
    const auto documented = knownForgeVersion(build);
    if (!documented.isEmpty()) {
        if (loaderKind != QStringLiteral("forge")
            || !forgeBuildEquals(gameVersion, documented, currentForge))
            appendUnique(&out, forgePairText(documented, build));
    }
    if (out.isEmpty() && catalog) {
        for (const auto &other : catalog->builds) {
            const auto forge = knownForgeVersion(other);
            if (!forge.isEmpty()) {
                appendUnique(&out, forgePairText(forge, other));
                break;
            }
        }
    }
    return out;
}

QStringList standaloneAlternative(const OptiFineBuild &build)
{
    return {i18n::text("opti.compat.alternative.standalone").arg(displayName(build))};
}

} // namespace

QString optiFineLoaderKindName(const QString &loaderKind)
{
    const auto kind = normalizeLoaderKind(loaderKind);
    if (kind.isEmpty()) return i18n::text("opti.compat.loader.vanilla");
    if (kind == QStringLiteral("forge")) return QStringLiteral("Forge");
    if (kind == QStringLiteral("neoforge")) return QStringLiteral("NeoForge");
    if (kind == QStringLiteral("fabric")) return QStringLiteral("Fabric Loader");
    if (kind == QStringLiteral("quilt")) return QStringLiteral("Quilt Loader");
    if (kind == QStringLiteral("legacyfabric")) return QStringLiteral("Legacy Fabric");
    if (kind == QStringLiteral("liteloader")) return QStringLiteral("LiteLoader");
    return loaderKind;
}

QString optiFineCompatibilityLabel(OptiFineCompatibilityStatus status)
{
    switch (status) {
    case OptiFineCompatibilityStatus::Compatible: return i18n::text("opti.compat.status.compatible");
    case OptiFineCompatibilityStatus::Conflict: return i18n::text("opti.compat.status.conflict");
    case OptiFineCompatibilityStatus::Insufficient: return i18n::text("opti.compat.status.insufficient");
    case OptiFineCompatibilityStatus::NotSelected: break;
    }
    return i18n::text("opti.compat.status.not_selected");
}

OptiFineCompatibility evaluateOptiFineCombination(const QString &gameVersion,
                                                  const QString &loaderKind,
                                                  const QString &loaderBuild,
                                                  const OptiFineBuild &build,
                                                  const OptiFineCatalog *catalog)
{
    OptiFineCompatibility result;
    result.gameVersion = gameVersion.trimmed();
    result.loaderKind = normalizeLoaderKind(loaderKind);
    result.loaderBuild = loaderBuild.trimmed();
    result.optiFine = build;

    if (!build.isValid()) {
        result.status = OptiFineCompatibilityStatus::Insufficient;
        result.summary = i18n::text("opti.compat.summary.no_release");
        result.reason = i18n::text("opti.compat.reason.no_release");
        return result;
    }
    if (!result.gameVersion.isEmpty() && build.gameVersion != result.gameVersion) {
        result.status = OptiFineCompatibilityStatus::Insufficient;
        result.summary = i18n::text("opti.compat.summary.game_mismatch");
        result.reason = i18n::text("opti.compat.reason.game_mismatch")
                            .arg(displayName(build), build.gameVersion, result.gameVersion);
        return result;
    }

    const auto display = displayName(build);
    const auto downloadsEvidence = i18n::text("opti.compat.evidence.downloads_page")
        .arg(build.gameVersion, display,
             build.forgeVersion.trimmed().isEmpty() ? i18n::text("opti.compat.forge_pair_none")
                                                    : build.forgeVersion.trimmed());

    if (result.loaderKind.isEmpty()) {
        result.status = OptiFineCompatibilityStatus::Compatible;
        result.summary = i18n::text("opti.compat.summary.standalone")
                             .arg(build.gameVersion, display);
        result.reason = i18n::text("opti.compat.reason.standalone")
            .arg(build.gameVersion, display);
        result.evidence << downloadsEvidence;
        result.evidence << i18n::text("opti.compat.evidence.changelog")
                               .arg(changelogUrl(build.fileName));
        return result;
    }

    if (result.loaderKind == QStringLiteral("forge")) {
        const auto selectedForge = normalizeForgeBuild(build.gameVersion, result.loaderBuild);
        const auto documented = knownForgeVersion(build);
        if (selectedForge.isEmpty()) {
            result.status = OptiFineCompatibilityStatus::Insufficient;
            result.summary = i18n::text("opti.compat.summary.no_forge_build");
            result.reason = i18n::text("opti.compat.reason.no_forge_build")
                                .arg(display);
            result.alternatives = forgeAlternatives(catalog, build.gameVersion, result.loaderKind,
                                                    result.loaderBuild, build);
            return result;
        }
        if (!documented.isEmpty() && forgeBuildEquals(build.gameVersion, documented, selectedForge)) {
            result.status = OptiFineCompatibilityStatus::Compatible;
            result.summary = i18n::text("opti.compat.summary.forge_pair_exact")
                                 .arg(selectedForge, display);
            result.reason = i18n::text("opti.compat.reason.forge_pair_exact")
                .arg(display, documented);
            if (forgeBuildAbove(build.gameVersion, selectedForge, QStringLiteral("47.0.3"))) {
                // 官方更新日志与运行日志（OptiFine Config）都记载：Forge 高于 47.0.3 时
                // 抗锯齿被禁用（与 ELS 冲突）。它同样适用于官方标注的配套组合，属于
                // 功能限制而不是组合不可用，因此作为提示保留而不拦截。
                result.reason += i18n::text("opti.compat.reason.forge_pair_exact_els_limit")
                                     .arg(selectedForge);
                result.summary += i18n::text("opti.compat.summary.els_limit_suffix");
            }
            result.evidence << downloadsEvidence;
            result.evidence << i18n::text("opti.compat.evidence.changelog_forge_compatible")
                                   .arg(changelogUrl(build.fileName), documented);
            return result;
        }

        // 已知冲突：官方更新日志明确不兼容 Forge，或 I5 对高版本 Forge 的 ELS 冲突。
        for (const auto &entry : kNotCompatibleWithForge) {
            if (build.gameVersion == QLatin1String(entry.gameVersion)
                && build.build == QLatin1String(entry.optiFineBuild)) {
                result.status = OptiFineCompatibilityStatus::Conflict;
                result.summary = i18n::text("opti.compat.summary.forge_conflict")
                                     .arg(display);
                result.reason = i18n::text("opti.compat.reason.forge_conflict")
                    .arg(changelogUrl(entry.changelogFile), QString::fromLatin1(entry.quote),
                         selectedForge, display);
                result.evidence << i18n::text("opti.compat.evidence.changelog_quote")
                                       .arg(changelogUrl(entry.changelogFile),
                                            QString::fromLatin1(entry.quote));
                result.evidence << downloadsEvidence;
                result.alternatives = standaloneAlternative(build);
                for (const auto &alt : forgeAlternatives(catalog, build.gameVersion,
                                                         result.loaderKind, result.loaderBuild,
                                                         build))
                    appendUnique(&result.alternatives, alt);
                return result;
            }
        }
        result.status = OptiFineCompatibilityStatus::Insufficient;
        if (documented.isEmpty()) {
            result.summary = i18n::text("opti.compat.summary.forge_no_documented_pair")
                                 .arg(display);
            result.reason = i18n::text("opti.compat.reason.forge_no_documented_pair")
                .arg(display,
                     build.preview ? i18n::text("opti.compat.forge_pair_preview_suffix") : QString(),
                     selectedForge);
        } else {
            result.summary = i18n::text("opti.compat.summary.forge_pair_mismatch")
                                 .arg(selectedForge, display);
            result.reason = i18n::text("opti.compat.reason.forge_pair_mismatch")
                .arg(display, documented, selectedForge);
            if (forgeBuildAbove(build.gameVersion, selectedForge, QStringLiteral("47.0.3"))) {
                result.reason += i18n::text("opti.compat.reason.forge_pair_mismatch_els_note");
            }
        }
        result.evidence << downloadsEvidence;
        result.alternatives = forgeAlternatives(catalog, build.gameVersion, result.loaderKind,
                                                result.loaderBuild, build);
        appendUnique(&result.alternatives,
                     i18n::text("opti.compat.alternative.forge_or_standalone")
                         .arg(selectedForge, display));
        return result;
    }

    // NeoForge：官方更新日志只为 I6 给出过 `compatible with NeoForge 47.1.56`。
    // 组合安装复用 Forge 兼容模组路径（NeoForge 1.20.1 同样从实例 mods/ 加载），
    // 按发布方记载判定为兼容；该组合尚未在本机实机验证，结论与原因中如实说明。
    if (result.loaderKind == QStringLiteral("neoforge")) {
        QString quote;
        QString changelogFile;
        const auto documented = knownNeoForgeVersion(build, &quote, &changelogFile);
        const auto selectedNeoForge = normalizeForgeBuild(build.gameVersion, result.loaderBuild);
        if (selectedNeoForge.isEmpty()) {
            result.status = OptiFineCompatibilityStatus::Insufficient;
            result.summary = i18n::text("opti.compat.summary.no_neoforge_build");
            result.reason = i18n::text("opti.compat.reason.no_neoforge_build")
                                .arg(display);
            result.alternatives = standaloneAlternative(build);
            return result;
        }
        if (!documented.isEmpty()
            && forgeBuildEquals(build.gameVersion, documented, selectedNeoForge)) {
            result.status = OptiFineCompatibilityStatus::Compatible;
            result.summary = i18n::text("opti.compat.summary.neoforge_pair_exact").arg(selectedNeoForge,
                                                                              display);
            result.reason = i18n::text("opti.compat.reason.neoforge_pair_exact")
                             .arg(changelogUrl(changelogFile), quote);
            result.evidence << i18n::text("opti.compat.evidence.changelog_quote")
                                   .arg(changelogUrl(changelogFile), quote);
            result.evidence << downloadsEvidence;
            result.alternatives = standaloneAlternative(build);
            for (const auto &alt : forgeAlternatives(catalog, build.gameVersion,
                                                     QStringLiteral("forge"), {}, build))
                appendUnique(&result.alternatives, alt);
            return result;
        }
        if (!documented.isEmpty()) {
            result.status = OptiFineCompatibilityStatus::Insufficient;
            result.summary = i18n::text("opti.compat.summary.neoforge_pair_mismatch")
                                 .arg(selectedNeoForge, display);
            result.reason = i18n::text("opti.compat.reason.neoforge_pair_mismatch")
                                .arg(changelogUrl(changelogFile), quote, documented,
                                     selectedNeoForge);
            result.evidence << i18n::text("opti.compat.evidence.changelog_quote")
                                   .arg(changelogUrl(changelogFile), quote);
            result.evidence << downloadsEvidence;
            result.alternatives << i18n::text("opti.compat.alternative.neoforge_documented_pair")
                                       .arg(documented, display);
            result.alternatives << standaloneAlternative(build);
            for (const auto &alt : forgeAlternatives(catalog, build.gameVersion,
                                                     QStringLiteral("forge"), {}, build))
                appendUnique(&result.alternatives, alt);
            return result;
        }
        result.status = OptiFineCompatibilityStatus::Insufficient;
        result.summary = i18n::text("opti.compat.summary.neoforge_no_documented_pair")
                             .arg(selectedNeoForge, display);
        result.reason = i18n::text("opti.compat.reason.neoforge_no_documented_pair")
            .arg(selectedNeoForge, display);
        result.evidence << downloadsEvidence;
        result.alternatives = standaloneAlternative(build);
        for (const auto &alt : forgeAlternatives(catalog, build.gameVersion,
                                                 QStringLiteral("forge"), {}, build))
            appendUnique(&result.alternatives, alt);
        return result;
    }

    result.status = OptiFineCompatibilityStatus::Insufficient;
    result.summary = i18n::text("opti.compat.summary.other_loader_insufficient")
                         .arg(display, optiFineLoaderKindName(result.loaderKind));
    result.reason = i18n::text("opti.compat.reason.other_loader_insufficient")
        .arg(optiFineLoaderKindName(result.loaderKind), display);
    result.evidence << downloadsEvidence;
    result.alternatives = standaloneAlternative(build);
    for (const auto &alt : forgeAlternatives(catalog, build.gameVersion, QStringLiteral("forge"),
                                             {}, build))
        appendUnique(&result.alternatives, alt);
    appendUnique(&result.alternatives,
                 i18n::text("opti.compat.alternative.other_loader_or_standalone")
                     .arg(optiFineLoaderKindName(result.loaderKind), result.loaderBuild));
    return result;
}

QVector<OptiFineCompatibility> evaluateOptiFineChoices(const OptiFineCatalog &catalog,
                                                       const QString &loaderKind,
                                                       const QString &loaderBuild)
{
    QVector<OptiFineCompatibility> results;
    for (const auto &build : catalog.builds)
        results.append(evaluateOptiFineCombination(catalog.gameVersion, loaderKind, loaderBuild,
                                                   build, &catalog));
    return results;
}
