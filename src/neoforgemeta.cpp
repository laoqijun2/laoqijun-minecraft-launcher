#include "neoforgemeta.h"

#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QVersionNumber>
#include <QXmlStreamReader>
#include <algorithm>

namespace {

const QString neoforgeBaseUrl = QStringLiteral("https://maven.neoforged.net/releases/");
const QString neoforgeKeyFingerprint = QStringLiteral(
    "3E1F022858F81600E8268DCCB92D967CB16CE1EF");

bool safeToken(const QString &value)
{
    if (value.isEmpty() || value.size() > 160) return false;
    static const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9._+\\-]+$"));
    return allowed.match(value).hasMatch() && !value.contains(QStringLiteral(".."));
}

bool digits(const QString &value)
{
    if (value.isEmpty()) return false;
    for (const auto ch : value) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) return false;
    }
    return true;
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

QUrl sidecar(const QUrl &url, const QString &suffix)
{
    if (url.isEmpty()) return {};
    QUrl result = url;
    result.setPath(result.path() + suffix);
    return result;
}

} // namespace

QString neoforgeGameVersionPrefix(const QString &gameVersion)
{
    const auto mc = gameVersion.trimmed();
    if (mc == QStringLiteral("1.20.1")) return QStringLiteral("1.20.1");
    if (mc.startsWith(QStringLiteral("1."))) {
        const auto parts = mc.split(QLatin1Char('.'));
        if (parts.size() < 2 || parts.size() > 3) return {};
        if (!digits(parts.at(1))) return {};
        const auto minor = parts.at(1);
        const auto patch = parts.size() == 3 ? parts.at(2) : QStringLiteral("0");
        if (!digits(patch)) return {};
        // NeoForge 1.20.2 起按 Minecraft 次版本与补丁版本编号；1.20.1 是早期 forge 制品。
        if (minor.toInt() < 20 || (minor.toInt() == 20 && patch.toInt() < 2)) return {};
        return minor + QLatin1Char('.') + patch;
    }
    // 26.x：NeoForge 版本号的第三段为 0 时属于次版本（26.1.0.5 -> MC 26.1），
    // 非 0 时属于补丁版本（26.1.2.88 -> MC 26.1.2）；映射回版本前缀。
    static const QRegularExpression release(QStringLiteral("^\\d+(?:\\.\\d+)+$"));
    if (!release.match(mc).hasMatch()) return {};
    const auto parts = mc.split(QLatin1Char('.'));
    if (parts.size() == 2) return mc + QStringLiteral(".0");
    if (parts.size() == 3) return mc;
    return {};
}

bool neoforgeSupportsGameVersion(const QString &gameVersion)
{
    return !neoforgeGameVersionPrefix(gameVersion).isEmpty();
}

QString neoforgeArtifact(const QString &gameVersion)
{
    const auto prefix = neoforgeGameVersionPrefix(gameVersion);
    if (prefix.isEmpty()) return {};
    return gameVersion.trimmed() == QStringLiteral("1.20.1")
        ? QStringLiteral("forge")
        : QStringLiteral("neoforge");
}

QUrl neoforgeMavenMetadataUrl(const QString &gameVersion)
{
    const auto artifact = neoforgeArtifact(gameVersion);
    if (artifact.isEmpty()) return {};
    return QUrl(neoforgeBaseUrl + QStringLiteral("net/neoforged/") + artifact
                + QStringLiteral("/maven-metadata.xml"));
}

QUrl neoforgeInstallerUrl(const QString &gameVersion, const QString &mavenVersion)
{
    const auto artifact = neoforgeArtifact(gameVersion);
    const auto version = mavenVersion.trimmed();
    if (artifact.isEmpty() || !safeToken(version)) return {};
    return QUrl(neoforgeBaseUrl + QStringLiteral("net/neoforged/") + artifact + QLatin1Char('/')
                + version + QLatin1Char('/') + artifact + QLatin1Char('-') + version
                + QStringLiteral("-installer.jar"));
}

QUrl neoforgeInstallerSha1Url(const QString &gameVersion, const QString &mavenVersion)
{
    return sidecar(neoforgeInstallerUrl(gameVersion, mavenVersion), QStringLiteral(".sha1"));
}

QUrl neoforgeInstallerSignatureUrl(const QUrl &installerUrl)
{
    return sidecar(installerUrl, QStringLiteral(".asc"));
}

bool neoforgeInstallerUrlTrusted(const QUrl &url, const QString &gameVersion)
{
    return forgeInstallerUrlTrusted(url, LoaderKind::NeoForge, gameVersion);
}

QString neoforgeMavenVersion(const QString &gameVersion, const QString &build, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return QString();
    };
    const auto mc = gameVersion.trimmed();
    if (mc.isEmpty()) return fail(i18n::text("forge.meta.error.game_version_missing"));
    if (!safeToken(mc)) return fail(i18n::text("forge.meta.error.game_version_unsafe_path").arg(mc));
    const auto artifact = neoforgeArtifact(mc);
    if (artifact.isEmpty())
        return fail(i18n::text("forge.neoforge.meta.error.no_release_for_version").arg(mc));
    auto value = build.trimmed();
    if (value.isEmpty())
        return fail(i18n::text("forge.neoforge.meta.error.version_required")
                        .arg(mc == QStringLiteral("1.20.1") ? QStringLiteral("47.1.106")
                                                            : QStringLiteral("21.1.209")));
    const auto prefix = neoforgeGameVersionPrefix(mc);
    if (mc == QStringLiteral("1.20.1")) {
        // 允许粘贴 47.1.106、1.20.1-47.1.106 或 1.20.1-forge-47.1.106。
        if (value.startsWith(QStringLiteral("1.20.1-forge-")))
            value = value.mid(QStringLiteral("1.20.1-forge-").size());
        else if (value.startsWith(QStringLiteral("1.20.1-")))
            value = value.mid(QStringLiteral("1.20.1-").size());
        else if (value.contains(QLatin1Char('-'))
                 && QRegularExpression(QStringLiteral("^\\d+\\.\\d+(?:\\.\\d+)?-"))
                        .match(value)
                        .hasMatch())
            return fail(i18n::text("forge.neoforge.meta.error.build_wrong_game_version").arg(build.trimmed(), mc));
        if (!safeToken(value))
            return fail(i18n::text("forge.neoforge.meta.error.build_unsafe_path")
                            .arg(build.trimmed()));
        // 1.20.1 的 NeoForge 发布线是 47.1.x；47.4.x 属于 Forge，不能混用。
        if (!value.startsWith(QStringLiteral("47.1.")))
            return fail(i18n::text("forge.neoforge.meta.error.legacy_build_format")
                            .arg(build.trimmed()));
        if (error) error->clear();
        return QStringLiteral("1.20.1-") + value;
    }
    if (value.startsWith(QStringLiteral("neoforge-"))) value = value.mid(9);
    if (!safeToken(value))
        return fail(i18n::text("forge.neoforge.meta.error.build_unsafe_path").arg(build.trimmed()));
    // 明确的 Forge 风格（1.21.1-47.x）不能当作 NeoForge 构建。
    if (QRegularExpression(QStringLiteral("^\\d+\\.\\d+(?:\\.\\d+)?-"))
            .match(value)
            .hasMatch())
        return fail(i18n::text("forge.neoforge.meta.error.forge_style_build")
                        .arg(build.trimmed(), mc, prefix));
    if (!value.startsWith(prefix + QLatin1Char('.')))
        return fail(i18n::text("forge.neoforge.meta.error.build_prefix_mismatch")
                        .arg(build.trimmed(), mc, prefix));
    if (error) error->clear();
    return value;
}

int neoforgeJavaMajorHint(const QString &gameVersion)
{
    const auto parsed = QVersionNumber::fromString(gameVersion.trimmed());
    if (parsed.isNull() || parsed.segmentCount() < 2) return 0;
    // 26.x 的 Java 要求以 Minecraft 版本描述为准；不凭旧知识猜测。
    if (parsed >= QVersionNumber(26)) return 0;
    return forgeJavaMajorHint(gameVersion);
}

bool parseNeoForgeMavenMetadata(const QByteArray &xml, const QString &gameVersion,
                                ForgeCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        catalog->error = message;
        if (error) *error = message;
        return false;
    };
    const auto mc = gameVersion.trimmed();
    *catalog = ForgeCatalog{};
    catalog->kind = LoaderKind::NeoForge;
    catalog->gameVersion = mc;
    const auto artifact = neoforgeArtifact(mc);
    if (artifact.isEmpty())
        return fail(i18n::text("forge.neoforge.meta.error.no_release_for_version").arg(mc));
    if (xml.isEmpty()) return fail(i18n::text("forge.neoforge.meta.error.maven_metadata_empty"));

    QXmlStreamReader reader(xml);
    QStringList rawVersions;
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement()) continue;
        if (reader.name() != QStringLiteral("version")) continue;
        const auto text = reader.readElementText().trimmed();
        if (safeToken(text)) rawVersions << text;
    }
    if (reader.hasError())
        return fail(i18n::text("forge.neoforge.meta.error.maven_metadata_invalid_xml")
                        .arg(reader.errorString()));
    if (rawVersions.isEmpty())
        return fail(i18n::text("forge.neoforge.meta.error.maven_metadata_no_versions"));

    const auto prefix = neoforgeGameVersionPrefix(mc);
    const bool legacy = artifact == QStringLiteral("forge");
    QSet<QString> seen;
    for (const auto &version : rawVersions) {
        QString build;
        QString mavenVersion;
        QString fullId;
        if (legacy) {
            if (!version.startsWith(QStringLiteral("1.20.1-"))) continue;
            build = version.mid(QStringLiteral("1.20.1-").size());
            if (build.isEmpty() || !build.startsWith(QStringLiteral("47.1."))) continue;
            mavenVersion = version;
            fullId = QStringLiteral("1.20.1-forge-") + build;
        } else {
            if (!version.startsWith(prefix + QLatin1Char('.'))) continue;
            build = version;
            mavenVersion = version;
            fullId = QStringLiteral("neoforge-") + version;
        }
        if (!safeToken(mavenVersion) || seen.contains(build)) continue;
        seen.insert(build);
        ForgeBuild entry;
        entry.kind = LoaderKind::NeoForge;
        entry.gameVersion = mc;
        entry.build = build;
        entry.mavenVersion = mavenVersion;
        entry.fullId = fullId;
        entry.installerUrl = neoforgeInstallerUrl(mc, mavenVersion);
        entry.requiredJavaMajor = neoforgeJavaMajorHint(mc);
        entry.modernInstaller = true;
        entry.recommended = false;
        entry.latest = false;
        const bool prerelease = version.contains(QLatin1Char('-'))
            || version.contains(QLatin1Char('+'));
        if (prerelease)
            entry.notes << i18n::text("forge.neoforge.meta.note.prerelease").arg(build);
        catalog->builds.append(entry);
    }
    if (catalog->builds.isEmpty())
        return fail(i18n::text("forge.neoforge.meta.error.no_release_in_metadata")
                        .arg(mc));

    // 版本从新到旧；同一版本号下稳定版排在测试版之前，避免把测试版当作推荐。
    auto versionKey = [legacy](const ForgeBuild &entry) {
        return QVersionNumber::fromString(legacy ? entry.build : entry.mavenVersion);
    };
    // 1.20.1 的 mavenVersion 形如 1.20.1-47.1.106，连字符是游戏版本分隔符，
    // 测试版后缀要看 build 本身；1.20.2+ 的 build 就是完整版本号。
    auto prerelease = [](const ForgeBuild &entry) {
        return entry.build.contains(QLatin1Char('-'))
            || entry.build.contains(QLatin1Char('+'));
    };
    std::stable_sort(catalog->builds.begin(), catalog->builds.end(),
                     [&](const ForgeBuild &left, const ForgeBuild &right) {
                         const auto l = versionKey(left);
                         const auto r = versionKey(right);
                         if (l.isNull() != r.isNull()) return l.isNull();
                         if (l != r) return l > r;
                         const bool lp = prerelease(left);
                         const bool rp = prerelease(right);
                         if (lp != rp) return !lp;
                         return left.mavenVersion > right.mavenVersion;
                     });

    const ForgeBuild *recommended = nullptr;
    for (const auto &entry : catalog->builds) {
        if (!prerelease(entry)) {
            recommended = &entry;
            break;
        }
    }
    if (recommended) {
        catalog->recommendedBuild = recommended->build;
        for (auto &entry : catalog->builds)
            entry.recommended = entry.build == catalog->recommendedBuild;
        catalog->notes << i18n::text("forge.neoforge.meta.note.recommended_stable").arg(recommended->build);
    } else {
        catalog->notes << i18n::text("forge.neoforge.meta.note.no_stable_release");
    }
    catalog->latestBuild = catalog->builds.first().build;
    for (auto &entry : catalog->builds)
        entry.latest = entry.build == catalog->latestBuild;
    if (catalog->builds.first().requiredJavaMajor <= 0)
        catalog->notes << i18n::text("forge.neoforge.meta.note.java_from_vanilla").arg(mc);
    if (error) error->clear();
    return true;
}

bool loadNeoForgeCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                         const QString &cacheDirectory, ForgeCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        catalog->error = message;
        if (error) *error = message;
        return false;
    };
    const auto mc = gameVersion.trimmed();
    *catalog = ForgeCatalog{};
    catalog->kind = LoaderKind::NeoForge;
    catalog->gameVersion = mc;
    if (mc.isEmpty()) return fail(i18n::text("forge.meta.error.game_version_missing"));
    if (!neoforgeSupportsGameVersion(mc))
        return fail(i18n::text("forge.neoforge.meta.error.unsupported_game_version")
                        .arg(mc));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));

    const auto metadataUrl = neoforgeMavenMetadataUrl(mc);
    const auto artifact = neoforgeArtifact(mc);
    const auto cacheFile = cacheDirectory.isEmpty()
        ? QString()
        : QDir(cacheDirectory).filePath(QStringLiteral("neoforge-%1-maven-metadata.xml")
                                            .arg(artifact));

    QByteArray body;
    QString failure;
    // fetch 已由调用方按下载来源策略包装（policyLoaderFetch）：自动模式可换源，锁定模式
    // 只向锁定来源请求，并在这里返回可展示的暂停/恢复说明。这里只认官方 URL。
    const bool online = fetch(metadataUrl, &body, &failure)
        && body.size() <= 64LL * 1024 * 1024;
    if (online) {
        writeCachedBody(cacheFile, body);
    } else if (!readCachedBody(cacheFile, &body)) {
        return fail(i18n::text("forge.neoforge.meta.error.metadata_unavailable")
                        .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure));
    } else {
        catalog->fromCache = true;
        catalog->notes << i18n::text("forge.neoforge.meta.note.using_cached_metadata")
                              .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure);
    }

    ForgeCatalog parsed;
    QString parseError;
    if (!parseNeoForgeMavenMetadata(body, mc, &parsed, &parseError)) return fail(parseError);
    catalog->builds = parsed.builds;
    catalog->recommendedBuild = parsed.recommendedBuild;
    catalog->latestBuild = parsed.latestBuild;
    catalog->notes += parsed.notes;
    if (error) error->clear();
    return true;
}

bool fetchNeoForgeInstallerSha1(const QUrl &installerUrl, const CatalogFetch &fetch, QString *sha1,
                                QString *error)
{
    if (sha1) sha1->clear();
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!neoforgeInstallerUrlTrusted(installerUrl))
        return fail(i18n::text("forge.neoforge.meta.error.untrusted_installer_url")
                        .arg(installerUrl.toString()));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));
    const auto sidecarUrl = sidecar(installerUrl, QStringLiteral(".sha1"));
    QByteArray body;
    QString failure;
    // fetch 已按来源策略包装；loaderMetadataCategory 把 .sha1 归为 BMCLAPI 不提供的
    // 「NeoForge 校验值」，自动模式只向官方源请求，锁定 BMCLAPI 时不发出越权请求。
    if (!fetch(sidecarUrl, &body, &failure))
        return fail(i18n::text("forge.neoforge.meta.error.installer_sha1_fetch_failed")
                        .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure));
    QString parseError;
    const auto parsed = parseForgeInstallerSha1(body, &parseError);
    if (parsed.isEmpty())
        return fail(i18n::text("forge.neoforge.meta.error.sha1_unrecognized").arg(parseError));
    if (sha1) *sha1 = parsed;
    if (error) error->clear();
    return true;
}

bool fetchNeoForgeInstallerSignature(const QUrl &installerUrl, const CatalogFetch &fetch,
                                     QByteArray *armored, QString *error)
{
    if (armored) armored->clear();
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (!neoforgeInstallerUrlTrusted(installerUrl))
        return fail(i18n::text("forge.neoforge.meta.error.untrusted_installer_url")
                        .arg(installerUrl.toString()));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));
    const auto url = sidecar(installerUrl, QStringLiteral(".asc"));
    QByteArray body;
    QString failure;
    // 官方 .asc 同时由官方源与 BMCLAPI 映射提供；来源策略负责选择/锁定。
    if (!fetch(url, &body, &failure))
        return fail(i18n::text("forge.neoforge.meta.error.installer_signature_fetch_failed")
                        .arg(failure.isEmpty() ? i18n::text("forge.common.fetch_failed") : failure));
    if (body.size() > 64 * 1024 || !body.contains("-----BEGIN PGP SIGNATURE-----")
        || !body.contains("-----END PGP SIGNATURE-----"))
        return fail(i18n::text("forge.neoforge.meta.error.invalid_installer_signature"));
    if (armored) *armored = body;
    if (error) error->clear();
    return true;
}

QString neoforgedKeyFingerprint()
{
    return neoforgeKeyFingerprint;
}

QString neoforgedPublicKeyArmored()
{
    return QStringLiteral(
        "-----BEGIN PGP PUBLIC KEY BLOCK-----\n"
        "\n"
        "xjMEZT1CqhYJKwYBBAHaRw8BAQdAlEOI1MkYvniG/usF2awIumJ84WZfnrVnohG2\n"
        "MkTELD/NIU5lb0ZvcmdlZCA8Y29udGFjdEBuZW9mb3JnZWQubmV0PsKaBBMWCgBC\n"
        "AhsDBQsJCAcCAyICAQYVCgkICwIEFgIDAQIeBwIXgBYhBD4fAihY+BYA6CaNzLkt\n"
        "lnyxbOHvBQJlPUQhBQkPYjI0AAoJELktlnyxbOHvT0QBAIlGVLQlWVwCthuos+Tc\n"
        "uSz9lFYHlKjAX24KaBnb48N8AP9LXY5Nyp5ty3NO6KJ5ClUJMHv4Dihk17ei23PJ\n"
        "+z+uA844BGU9QqoSCisGAQQBl1UBBQEBB0AiMynMJ5AFvx56rcGpDCoE0VlSxNUY\n"
        "pdPjAUQg07e/RAMBCAfCfgQYFgoAJgIbDBYhBD4fAihY+BYA6CaNzLktlnyxbOHv\n"
        "BQJlPUQiBQkPYjI1AAoJELktlnyxbOHvHGABANryF+LHHzcP5Jsjn+UVk94l0WCC\n"
        "2LYfkCPOqg1oVriuAP4oFs/zotiHqLnRPpwvH+FnOo2BCKfadbgLCyg+zS1bDA==\n"
        "=F9sh\n"
        "-----END PGP PUBLIC KEY BLOCK-----\n");
}
