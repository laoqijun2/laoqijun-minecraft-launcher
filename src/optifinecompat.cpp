#include "optifinecompat.h"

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
    return QStringLiteral("Forge %1 + OptiFine %2（官方下载页标注的配套组合）")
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
    return {QStringLiteral("独立安装 OptiFine %1（不选择模组加载器）").arg(displayName(build))};
}

} // namespace

QString optiFineLoaderKindName(const QString &loaderKind)
{
    const auto kind = normalizeLoaderKind(loaderKind);
    if (kind.isEmpty()) return QStringLiteral("原版");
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
    case OptiFineCompatibilityStatus::Compatible: return QStringLiteral("兼容（有发布方依据）");
    case OptiFineCompatibilityStatus::Conflict: return QStringLiteral("已知冲突（写入前拦截）");
    case OptiFineCompatibilityStatus::Insufficient: return QStringLiteral("依据不足（不能确认可用）");
    case OptiFineCompatibilityStatus::NotSelected: break;
    }
    return QStringLiteral("未选择");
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
        result.summary = QStringLiteral("没有有效的 OptiFine 发行版");
        result.reason = QStringLiteral("请选择一个有效的 OptiFine 发行版");
        return result;
    }
    if (!result.gameVersion.isEmpty() && build.gameVersion != result.gameVersion) {
        result.status = OptiFineCompatibilityStatus::Insufficient;
        result.summary = QStringLiteral("OptiFine 发行版与游戏版本不匹配");
        result.reason = QStringLiteral("OptiFine %1 对应 Minecraft %2，与当前游戏版本 %3 不一致")
                            .arg(displayName(build), build.gameVersion, result.gameVersion);
        return result;
    }

    const auto display = displayName(build);
    const auto downloadsEvidence = QStringLiteral(
        "OptiFine 官方下载页 https://optifine.net/downloads：Minecraft %1 → OptiFine %2（Forge 配套：%3）")
        .arg(build.gameVersion, display,
             build.forgeVersion.trimmed().isEmpty() ? QStringLiteral("无/未列出")
                                                    : build.forgeVersion.trimmed());

    if (result.loaderKind.isEmpty()) {
        result.status = OptiFineCompatibilityStatus::Compatible;
        result.summary = QStringLiteral("独立安装：Minecraft %1 + OptiFine %2（不添加模组加载器）")
                             .arg(build.gameVersion, display);
        result.reason = QStringLiteral(
            "OptiFine 官方下载页为 Minecraft %1 收录了 %2；独立安装只需要匹配的原版游戏与 "
            "Java，不涉及加载器配对。官方安装器会写入独立版本目录，不改写原版版本与原实例。")
            .arg(build.gameVersion, display);
        result.evidence << downloadsEvidence;
        result.evidence << QStringLiteral("OptiFine 官方更新日志：%1")
                               .arg(changelogUrl(build.fileName));
        return result;
    }

    if (result.loaderKind == QStringLiteral("forge")) {
        const auto selectedForge = normalizeForgeBuild(build.gameVersion, result.loaderBuild);
        const auto documented = knownForgeVersion(build);
        if (selectedForge.isEmpty()) {
            result.status = OptiFineCompatibilityStatus::Insufficient;
            result.summary = QStringLiteral("尚未选择 Forge 构建");
            result.reason = QStringLiteral("需要先选定具体 Forge 构建，才能与 OptiFine %1 核对")
                                .arg(display);
            result.alternatives = forgeAlternatives(catalog, build.gameVersion, result.loaderKind,
                                                    result.loaderBuild, build);
            return result;
        }
        if (!documented.isEmpty() && forgeBuildEquals(build.gameVersion, documented, selectedForge)) {
            result.status = OptiFineCompatibilityStatus::Compatible;
            result.summary = QStringLiteral("Forge %1 + OptiFine %2：官方标注的精确配套组合")
                                 .arg(selectedForge, display);
            result.reason = QStringLiteral(
                "OptiFine 官方下载页为 OptiFine %1 标注 Forge %2 配套，官方更新日志写明 compatible with "
                "Forge %2；安装时把官方安装包作为 Forge 模组放进实例 mods/，由 Forge 加载。")
                .arg(display, documented);
            if (forgeBuildAbove(build.gameVersion, selectedForge, QStringLiteral("47.0.3"))) {
                // 官方更新日志与运行日志（OptiFine Config）都记载：Forge 高于 47.0.3 时
                // 抗锯齿被禁用（与 ELS 冲突）。它同样适用于官方标注的配套组合，属于
                // 功能限制而不是组合不可用，因此作为提示保留而不拦截。
                result.reason += QStringLiteral(
                    "官方更新日志与运行日志同时记载：Forge 高于 47.0.3 时抗锯齿被禁用"
                    "（conflict with ELS）；当前 Forge %1 属于该范围，其余功能按官方兼容说明。")
                                     .arg(selectedForge);
                result.summary += QStringLiteral("；注意 Forge 高于 47.0.3 时抗锯齿被禁用（与 ELS 冲突）");
            }
            result.evidence << downloadsEvidence;
            result.evidence << QStringLiteral("OptiFine 官方更新日志（%1）：compatible with Forge %2")
                                   .arg(changelogUrl(build.fileName), documented);
            return result;
        }

        // 已知冲突：官方更新日志明确不兼容 Forge，或 I5 对高版本 Forge 的 ELS 冲突。
        for (const auto &entry : kNotCompatibleWithForge) {
            if (build.gameVersion == QLatin1String(entry.gameVersion)
                && build.build == QLatin1String(entry.optiFineBuild)) {
                result.status = OptiFineCompatibilityStatus::Conflict;
                result.summary = QStringLiteral("已知冲突：OptiFine %1 的官方更新日志写明不兼容 Forge")
                                     .arg(display);
                result.reason = QStringLiteral(
                    "OptiFine 官方更新日志（%1）原文：“%2”。当前选择的 Forge %3 与 %4 属于"
                    "发布方写明的冲突范围，已在写入任何文件前拦截。")
                    .arg(changelogUrl(entry.changelogFile), QString::fromLatin1(entry.quote),
                         selectedForge, display);
                result.evidence << QStringLiteral("OptiFine 官方更新日志（%1）：%2")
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
            result.summary = QStringLiteral("依据不足：OptiFine %1 没有文档记载的 Forge 配套")
                                 .arg(display);
            result.reason = QStringLiteral(
                "OptiFine 官方下载页没有为 OptiFine %1 标注 Forge 配套版本%2；当前选择 Forge %3，"
                "没有发布方兼容依据，也没有可引用的已知冲突结论。")
                .arg(display,
                     build.preview ? QStringLiteral("（预览版，Forge N/A）") : QString(),
                     selectedForge);
        } else {
            result.summary = QStringLiteral("依据不足：Forge %1 与 OptiFine %2 没有发布方兼容依据")
                                 .arg(selectedForge, display);
            result.reason = QStringLiteral(
                "OptiFine 官方下载页为 OptiFine %1 标注的 Forge 配套是 %2，不是当前选择的 Forge %3；"
                "没有发布方兼容依据，也没有可引用的已知冲突结论，因此不把它当成可用组合。")
                .arg(display, documented, selectedForge);
            if (forgeBuildAbove(build.gameVersion, selectedForge, QStringLiteral("47.0.3"))) {
                result.reason += QStringLiteral(
                    "另：官方更新日志与运行日志记载 Forge 高于 47.0.3 时抗锯齿被禁用"
                    "（conflict with ELS），这是功能限制提示，不是放行依据。");
            }
        }
        result.evidence << downloadsEvidence;
        result.alternatives = forgeAlternatives(catalog, build.gameVersion, result.loaderKind,
                                                result.loaderBuild, build);
        appendUnique(&result.alternatives,
                     QStringLiteral("只安装 Forge %1（不选 OptiFine），或只安装独立 OptiFine %2")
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
            result.summary = QStringLiteral("尚未选择 NeoForge 构建");
            result.reason = QStringLiteral("需要先选定具体 NeoForge 构建，才能与 OptiFine %1 核对")
                                .arg(display);
            result.alternatives = standaloneAlternative(build);
            return result;
        }
        if (!documented.isEmpty()
            && forgeBuildEquals(build.gameVersion, documented, selectedNeoForge)) {
            result.status = OptiFineCompatibilityStatus::Compatible;
            result.summary = QStringLiteral(
                "NeoForge %1 + OptiFine %2：官方更新日志记载的兼容组合").arg(selectedNeoForge,
                                                                              display);
            result.reason = QStringLiteral(
                "OptiFine 官方更新日志（%1）写明“%2”；组合安装复用 Forge 兼容模组路径：官方 "
                "OptiFine 安装器在隔离目录生成带 Forge 模组入口与已补丁类的库，放入实例 "
                "mods/ 由 NeoForge 加载（NeoForge 1.20.1 使用 Forge 兼容的模组入口）。"
                "该组合有发布方兼容记载，但本机尚未实机验证 NeoForge + OptiFine；安装器包"
                "不会直接放进 mods/。")
                             .arg(changelogUrl(changelogFile), quote);
            result.evidence << QStringLiteral("OptiFine 官方更新日志（%1）：%2")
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
            result.summary = QStringLiteral(
                "依据不足：NeoForge %1 与 OptiFine %2 不是更新日志记载的配套")
                                 .arg(selectedNeoForge, display);
            result.reason = QStringLiteral(
                "OptiFine 官方更新日志（%1）写明“%2”，记载的配套构建是 NeoForge %3，"
                "不是当前选择的 NeoForge %4；没有发布方兼容依据，不把该组合当成可用。")
                                .arg(changelogUrl(changelogFile), quote, documented,
                                     selectedNeoForge);
            result.evidence << QStringLiteral("OptiFine 官方更新日志（%1）：%2")
                                   .arg(changelogUrl(changelogFile), quote);
            result.evidence << downloadsEvidence;
            result.alternatives << QStringLiteral("NeoForge %1 + OptiFine %2（官方更新日志记载的"
                                                  "配套组合）")
                                       .arg(documented, display);
            result.alternatives << standaloneAlternative(build);
            for (const auto &alt : forgeAlternatives(catalog, build.gameVersion,
                                                     QStringLiteral("forge"), {}, build))
                appendUnique(&result.alternatives, alt);
            return result;
        }
        result.status = OptiFineCompatibilityStatus::Insufficient;
        result.summary = QStringLiteral("依据不足：NeoForge %1 与 OptiFine %2 没有文档记载的配套")
                             .arg(selectedNeoForge, display);
        result.reason = QStringLiteral(
            "OptiFine 官方更新日志只为 OptiFine HD U I6 记载了 NeoForge 47.1.56；"
            "没有 NeoForge %1 与 OptiFine %2 的兼容记录，不猜测可用性。")
            .arg(selectedNeoForge, display);
        result.evidence << downloadsEvidence;
        result.alternatives = standaloneAlternative(build);
        for (const auto &alt : forgeAlternatives(catalog, build.gameVersion,
                                                 QStringLiteral("forge"), {}, build))
            appendUnique(&result.alternatives, alt);
        return result;
    }

    result.status = OptiFineCompatibilityStatus::Insufficient;
    result.summary = QStringLiteral("依据不足：OptiFine %1 与 %2 没有发布方兼容依据")
                         .arg(display, optiFineLoaderKindName(result.loaderKind));
    result.reason = QStringLiteral(
        "OptiFine 官方下载页只为每个发行版标注 Forge 配套版本（更新日志另有 I6 与 NeoForge "
        "47.1.56 的记载，已按记载处理）；没有 %1 与 OptiFine %2 的兼容说明。第三方兼容模组"
        "不在发布方支持范围内，因此不把该组合当成可用。")
        .arg(optiFineLoaderKindName(result.loaderKind), display);
    result.evidence << downloadsEvidence;
    result.alternatives = standaloneAlternative(build);
    for (const auto &alt : forgeAlternatives(catalog, build.gameVersion, QStringLiteral("forge"),
                                             {}, build))
        appendUnique(&result.alternatives, alt);
    appendUnique(&result.alternatives,
                 QStringLiteral("只安装 %1 %2（不选 OptiFine）")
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
