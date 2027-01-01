#include "forgemeta.h"

#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <QSet>
#include <QVersionNumber>
#include <QXmlStreamReader>

namespace {

QString forgeBaseUrl()
{
    return QStringLiteral("https://maven.minecraftforge.net/net/minecraftforge/forge/");
}

bool safeToken(const QString &value)
{
    if (value.isEmpty() || value.size() > 128) return false;
    static const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9._+\\-]+$"));
    return allowed.match(value).hasMatch() && !value.contains(QStringLiteral(".."));
}

// Maven 版本里的游戏版本段：1.12.2-14.23.5.2860 -> 1.12.2。
QString leadingGameVersion(const QString &value)
{
    static const QRegularExpression leading(QStringLiteral("^(\\d+\\.\\d+(?:\\.\\d+)?)-"));
    const auto match = leading.match(value);
    return match.hasMatch() ? match.captured(1) : QString();
}

bool readCachedBody(const QString &path, QByteArray *body)
{
    if (path.isEmpty()) return false;
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) return false;
    *body = file.readAll();
    return !body->isEmpty();
}

void writeCachedBody(const QString &path, const QByteArray &body)
{
    if (path.isEmpty() || body.isEmpty()) return;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return;
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(body) == body.size()) file.commit();
}


} // namespace

bool ForgeBuild::isValid() const
{
    return !gameVersion.isEmpty() && safeToken(mavenVersion) && !build.isEmpty()
        && !fullId.isEmpty() && installerUrl.isValid();
}

const ForgeBuild *ForgeCatalog::build(const QString &wanted) const
{
    const auto normalized = wanted.trimmed();
    for (const auto &entry : builds) {
        if (entry.build == normalized) return &entry;
    }
    return nullptr;
}

QUrl forgeMavenMetadataUrl()
{
    return QUrl(forgeBaseUrl() + QStringLiteral("maven-metadata.xml"));
}

QUrl forgePromotionsUrl()
{
    return QUrl(QStringLiteral(
        "https://files.minecraftforge.net/net/minecraftforge/forge/promotions_slim.json"));
}

QUrl forgeInstallerUrl(const QString &mavenVersion)
{
    const auto token = mavenVersion.trimmed();
    if (!safeToken(token)) return {};
    return QUrl(forgeBaseUrl() + token + QStringLiteral("/forge-") + token
                + QStringLiteral("-installer.jar"));
}

QUrl forgeInstallerSha1Url(const QString &mavenVersion)
{
    auto url = forgeInstallerUrl(mavenVersion);
    if (url.isEmpty()) return {};
    url.setPath(url.path() + QStringLiteral(".sha1"));
    return url;
}

bool forgeInstallerUrlTrusted(const QUrl &url, LoaderKind kind, const QString &gameVersion)
{
    if (url.isEmpty() || !url.isValid()) return false;
    if (url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) return false;
    if (!url.userInfo().isEmpty() || !url.query().isEmpty() || !url.fragment().isEmpty())
        return false;
    const auto path = url.path();
    if (!path.endsWith(QStringLiteral("-installer.jar"))) return false;
    if (path.contains(QStringLiteral("..")) || path.contains(QStringLiteral("//"))) return false;
    const auto segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (kind == LoaderKind::NeoForge) {
        // .../releases/net/neoforged/{forge|neoforge}/<maven>/<artifact>-<maven>-installer.jar
        if (url.host().compare(QStringLiteral("maven.neoforged.net"), Qt::CaseInsensitive) != 0)
            return false;
        if (segments.size() != 6) return false;
        if (segments.at(0) != QStringLiteral("releases")
            || segments.at(1) != QStringLiteral("net")
            || segments.at(2) != QStringLiteral("neoforged"))
            return false;
        const auto artifact = segments.at(3);
        const auto maven = segments.at(4);
        if (artifact != QStringLiteral("forge") && artifact != QStringLiteral("neoforge"))
            return false;
        if (!safeToken(maven) || segments.at(5) != artifact + QLatin1Char('-') + maven
                + QStringLiteral("-installer.jar"))
            return false;
        // 制品与游戏版本必须配对：1.20.1 是早期 forge 制品（1.20.1-47.1.x），
        // 1.20.2 及以后是 neoforge 制品（21.1.209、26.1.2.88 等）。
        if (artifact == QStringLiteral("forge")) {
            if (!maven.startsWith(QStringLiteral("1.20.1-"))) return false;
            if (!gameVersion.isEmpty() && gameVersion != QStringLiteral("1.20.1")) return false;
            return true;
        }
        if (maven.startsWith(QStringLiteral("1.20.1-"))) return false;
        if (!gameVersion.isEmpty()) {
            QString prefix;
            if (gameVersion.startsWith(QStringLiteral("1."))) {
                const auto parts = gameVersion.split(QLatin1Char('.'));
                if (parts.size() < 2) return false;
                prefix = parts.at(1) + QLatin1Char('.')
                    + (parts.size() > 2 ? parts.at(2) : QStringLiteral("0"));
            } else {
                // 26.x：第三段为 0 的 NeoForge 版本属于次版本，否则属于补丁版本。
                const auto parts = gameVersion.split(QLatin1Char('.'));
                if (parts.size() == 2) prefix = gameVersion + QStringLiteral(".0");
                else if (parts.size() == 3) prefix = gameVersion;
                else return false;
            }
            if (!maven.startsWith(prefix + QLatin1Char('.'))) return false;
        }
        return true;
    }
    if (url.host().compare(QStringLiteral("maven.minecraftforge.net"), Qt::CaseInsensitive) != 0)
        return false;
    if (!path.startsWith(QStringLiteral("/net/minecraftforge/forge/"))) return false;
    // 路径必须落在某个具体 Maven 版本目录里：.../<maven>/forge-<maven>-installer.jar
    if (segments.size() != 5) return false;
    const auto maven = segments.at(3);
    if (!safeToken(maven) || segments.at(4) != QStringLiteral("forge-") + maven
            + QStringLiteral("-installer.jar"))
        return false;
    if (!gameVersion.isEmpty() && !maven.startsWith(gameVersion + QLatin1Char('-')))
        return false;
    return true;
}

QString forgeMavenVersion(const QString &gameVersion, const QString &build, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return QString();
    };
    const auto mc = gameVersion.trimmed();
    auto value = build.trimmed();
    if (mc.isEmpty()) return fail(i18n::text("forge.meta.error.game_version_missing"));
    if (!safeToken(mc)) return fail(i18n::text("forge.meta.error.game_version_unsafe_path").arg(mc));
    if (value.isEmpty()) return fail(i18n::text("forge.meta.error.forge_build_required"));
    // 允许直接粘贴 Maven 版本号：1.20.1-47.4.32。
    if (value.startsWith(mc + QLatin1Char('-'))) value = value.mid(mc.size() + 1);
    if (value.isEmpty()) return fail(i18n::text("forge.meta.error.forge_build_empty"));
    if (!safeToken(value))
        return fail(i18n::text("forge.meta.error.forge_build_unsafe_path").arg(build.trimmed()));
    const auto prefix = leadingGameVersion(value);
    if (!prefix.isEmpty() && prefix != mc)
        return fail(i18n::text("forge.meta.error.forge_build_version_mismatch")
                        .arg(value, prefix, mc));
    if (error) error->clear();
    return mc + QLatin1Char('-') + value;
}

int forgeJavaMajorHint(const QString &gameVersion)
{
    const auto parsed = QVersionNumber::fromString(gameVersion.trimmed());
    if (parsed.isNull() || parsed.segmentCount() < 2) return 0;
    if (parsed >= QVersionNumber(1, 20, 5)) return 21;
    if (parsed >= QVersionNumber(1, 18)) return 17;
    if (parsed >= QVersionNumber(1, 17)) return 16;
    if (parsed >= QVersionNumber(1, 12)) return 8;
    // 1.7.10 与更早的 Forge 需要 Java 8，但旧安装流程尚未验证。
    if (parsed >= QVersionNumber(1, 7)) return 8;
    return 0;
}

bool forgeUsesModernInstaller(const QString &gameVersion)
{
    const auto parsed = QVersionNumber::fromString(gameVersion.trimmed());
    if (parsed.isNull()) return false;
    return parsed >= QVersionNumber(1, 13);
}

bool parseForgeMavenMetadata(const QByteArray &xml, const QString &gameVersion,
                             ForgeCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        catalog->error = message;
        if (error) *error = message;
        return false;
    };
    const auto mc = gameVersion.trimmed();
    *catalog = ForgeCatalog{};
    catalog->kind = LoaderKind::Forge;
    catalog->gameVersion = mc;
    if (mc.isEmpty() || !safeToken(mc)) return fail(i18n::text("forge.meta.error.invalid_game_version"));
    if (xml.isEmpty()) return fail(i18n::text("forge.meta.error.maven_metadata_empty"));

    QXmlStreamReader reader(xml);
    QStringList mavenVersions;
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement()) continue;
        if (reader.name() != QStringLiteral("version")) continue;
        const auto text = reader.readElementText().trimmed();
        if (safeToken(text)) mavenVersions << text;
    }
    if (reader.hasError())
        return fail(i18n::text("forge.meta.error.maven_metadata_invalid_xml").arg(reader.errorString()));
    if (mavenVersions.isEmpty()) return fail(i18n::text("forge.meta.error.maven_metadata_no_versions"));

    QSet<QString> seen;
    for (const auto &maven : mavenVersions) {
        const auto prefix = mc + QLatin1Char('-');
        if (!maven.startsWith(prefix)) continue;
        const auto build = maven.mid(prefix.size());
        if (build.isEmpty() || seen.contains(build)) continue;
        seen.insert(build);
        ForgeBuild entry;
        entry.kind = LoaderKind::Forge;
        entry.gameVersion = mc;
        entry.build = build;
        entry.mavenVersion = maven;
        entry.fullId = mc + QStringLiteral("-forge-") + build;
        entry.installerUrl = forgeInstallerUrl(maven);
        entry.requiredJavaMajor = forgeJavaMajorHint(mc);
        entry.modernInstaller = forgeUsesModernInstaller(mc);
        if (!entry.modernInstaller)
            entry.notes << i18n::text("forge.meta.note.legacy_installer_unverified");
        if (entry.requiredJavaMajor <= 0)
            catalog->notes << i18n::text("forge.meta.note.java_requirement_unknown").arg(mc);
        catalog->builds.append(entry);
    }
    if (catalog->builds.isEmpty())
        return fail(i18n::text("forge.meta.error.no_paired_forge_build")
                        .arg(mc));
    // 官方 Maven 目录的排序不保证按构建号；界面按构建号从新到旧列出。
    std::stable_sort(catalog->builds.begin(), catalog->builds.end(),
                     [](const ForgeBuild &left, const ForgeBuild &right) {
                         const auto l = QVersionNumber::fromString(left.build);
                         const auto r = QVersionNumber::fromString(right.build);
                         if (l.isNull() != r.isNull()) return l.isNull();
                         return l > r;
                     });
    if (error) error->clear();
    return true;
}

bool markForgePromotions(const QByteArray &json, ForgeCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        catalog->error = message;
        if (error) *error = message;
        return false;
    };
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(json, &parseError);
    if (!document.isObject())
        return fail(i18n::text("forge.meta.error.promotions_invalid_json")
                        .arg(parseError.errorString()));
    const auto promos = document.object().value(QStringLiteral("promos")).toObject();
    if (promos.isEmpty()) return fail(i18n::text("forge.meta.error.promotions_missing"));
    const auto recommended = promos.value(catalog->gameVersion + QStringLiteral("-recommended"))
                                 .toString();
    const auto latest = promos.value(catalog->gameVersion + QStringLiteral("-latest")).toString();
    catalog->recommendedBuild = recommended;
    catalog->latestBuild = latest;
    for (auto &entry : catalog->builds) {
        entry.recommended = !recommended.isEmpty() && entry.build == recommended;
        entry.latest = !latest.isEmpty() && entry.build == latest;
    }
    if (recommended.isEmpty())
        catalog->notes << i18n::text("forge.meta.note.no_recommended_build")
                              .arg(catalog->gameVersion);
    if (error) error->clear();
    return true;
}

QString parseForgeInstallerSha1(const QByteArray &body, QString *error)
{
    const auto text = QString::fromLatin1(body).trimmed();
    static const QRegularExpression hashPattern(QStringLiteral("(^|[^0-9a-fA-F])([0-9a-fA-F]{40})([^0-9a-fA-F]|$)"));
    const auto match = hashPattern.match(text);
    if (!match.hasMatch()) {
        if (error) *error = i18n::text("forge.meta.error.sha1_invalid");
        return {};
    }
    if (error) error->clear();
    return match.captured(2).toLower();
}

bool fetchForgeInstallerSha1(const QUrl &installerUrl, const CatalogFetch &fetch, QString *sha1,
                             QString *error)
{
    if (sha1) sha1->clear();
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!forgeInstallerUrlTrusted(installerUrl))
        return fail(i18n::text("forge.meta.error.untrusted_installer_url")
                        .arg(installerUrl.toString()));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));
    QUrl sidecar = installerUrl;
    sidecar.setPath(sidecar.path() + QStringLiteral(".sha1"));
    QByteArray body;
    QString failure;
    if (!fetch(sidecar, &body, &failure))
        return fail(i18n::text("forge.meta.error.installer_sha1_fetch_failed")
                        .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure));
    QString parseError;
    const auto parsed = parseForgeInstallerSha1(body, &parseError);
    if (parsed.isEmpty()) return fail(parseError);
    if (sha1) *sha1 = parsed;
    if (error) error->clear();
    return true;
}

bool loadForgeCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                      const QString &cacheDirectory, ForgeCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        catalog->error = message;
        if (error) *error = message;
        return false;
    };
    const auto mc = gameVersion.trimmed();
    *catalog = ForgeCatalog{};
    catalog->gameVersion = mc;
    if (mc.isEmpty()) return fail(i18n::text("forge.meta.error.game_version_missing"));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));

    const auto metadataUrl = forgeMavenMetadataUrl();
    const auto metadataCache = cacheDirectory.isEmpty()
        ? QString()
        : QDir(cacheDirectory).filePath(QStringLiteral("forge-maven-metadata.xml"));
    const auto promotionsCache = cacheDirectory.isEmpty()
        ? QString()
        : QDir(cacheDirectory).filePath(QStringLiteral("forge-promotions.json"));

    QByteArray body;
    QString failure;
    const bool online = fetch(metadataUrl, &body, &failure);
    if (online) {
        writeCachedBody(metadataCache, body);
    } else if (!readCachedBody(metadataCache, &body)) {
        return fail(i18n::text("forge.meta.error.forge_metadata_unavailable")
                        .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure));
    } else {
        catalog->fromCache = true;
        catalog->notes << i18n::text("forge.meta.note.using_cached_forge_metadata")
                              .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure);
    }

    ForgeCatalog parsed;
    QString parseError;
    if (!parseForgeMavenMetadata(body, mc, &parsed, &parseError)) return fail(parseError);
    catalog->builds = parsed.builds;
    catalog->notes += parsed.notes;

    QByteArray promotions;
    QString promotionsFailure;
    if (fetch(forgePromotionsUrl(), &promotions, &promotionsFailure)) {
        writeCachedBody(promotionsCache, promotions);
    } else if (!readCachedBody(promotionsCache, &promotions)) {
        catalog->notes << i18n::text("forge.meta.note.promotions_unavailable")
                              .arg(promotionsFailure.isEmpty() ? i18n::text("forge.common.fetch_failed")
                                                               : promotionsFailure);
    } else {
        catalog->notes << i18n::text("forge.meta.note.using_cached_promotions");
    }
    if (!promotions.isEmpty()) {
        ForgeCatalog marked;
        marked.gameVersion = mc;
        marked.builds = catalog->builds;
        QString markError;
        if (markForgePromotions(promotions, &marked, &markError)) {
            catalog->builds = marked.builds;
            catalog->recommendedBuild = marked.recommendedBuild;
            catalog->latestBuild = marked.latestBuild;
            catalog->notes += marked.notes;
        } else {
            catalog->notes << markError;
        }
    }

    if (catalog->builds.isEmpty())
        return fail(i18n::text("forge.meta.error.no_paired_forge_build").arg(mc));
    if (error) error->clear();
    return true;
}
