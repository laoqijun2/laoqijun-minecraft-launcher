#include "optifinemeta.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QVersionNumber>

#include "i18n.h"

#include "versionmeta.h"

namespace {

constexpr qint64 kMaxDownloadsPageBytes = 8LL * 1024 * 1024;

// 构建标识与游戏版本只接受能直接用作路径段的字符；下划线和点用于版本号。
bool safeToken(const QString &value)
{
    if (value.isEmpty() || value.size() > 96) return false;
    static const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._+-]*$"));
    return allowed.match(value).hasMatch() && !value.contains(QStringLiteral(".."));
}

QString decodeEntities(QString text)
{
    text.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    text.replace(QStringLiteral("&#38;"), QStringLiteral("&"));
    text.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    text.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    text.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    text.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    text.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    text.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "));
    return text;
}

QString plainText(const QString &html)
{
    auto text = html;
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    text.remove(tags);
    text = decodeEntities(text);
    return text.simplified();
}

QByteArray readCachedPage(const QString &path)
{
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > kMaxDownloadsPageBytes) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

void writeCachedPage(const QString &path, const QByteArray &body)
{
    if (path.isEmpty() || body.isEmpty()) return;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return;
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(body) == body.size()) file.commit();
}

// 从一行下载表里取出一个 td 的纯文本内容；没有这一格时返回空。
QString cellText(const QString &rowHtml, const QString &className)
{
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    const QRegularExpression pattern(
        QStringLiteral("<td[^>]*class=['\"][^'\"]*\\b%1\\b[^'\"]*['\"][^>]*>(.*?)</td>")
            .arg(QRegularExpression::escape(className)),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    const auto match = pattern.match(rowHtml);
    return match.hasMatch() ? plainText(match.captured(1)) : QString();
}

QString rowFileName(const QString &rowHtml)
{
    // 下载链接同时出现在 Download（广告跳转包裹）与 Mirror 栏；取其中原始的 f= 参数。
    static const QRegularExpression link(
        QStringLiteral("(?:adloadx|downloadx)\\?f=([^&\"'<>\\s]+)"));
    const auto match = link.match(rowHtml);
    if (!match.hasMatch()) return {};
    return QUrl::fromPercentEncoding(match.captured(1).toUtf8());
}

} // namespace

bool OptiFineBuild::isValid() const
{
    if (!safeToken(gameVersion) || !safeToken(build) || fileName.isEmpty()) return false;
    if (!mcmeta::safeRelative(fileName) || fileName.contains('/')) return false;
    return fileName == (preview ? QStringLiteral("preview_") : QString())
            + QStringLiteral("OptiFine_") + gameVersion + QLatin1Char('_') + build
            + QStringLiteral(".jar");
}

QString OptiFineBuild::optiFineVersion() const
{
    return QStringLiteral("OptiFine_") + gameVersion + QLatin1Char('_') + build;
}

QString OptiFineBuild::fullId() const
{
    return gameVersion + QStringLiteral("-OptiFine_") + build;
}

const OptiFineBuild *OptiFineCatalog::build(const QString &wanted) const
{
    const auto normalized = wanted.trimmed();
    for (const auto &entry : builds) {
        if (entry.build == normalized) return &entry;
    }
    return nullptr;
}

const OptiFineBuild *OptiFineCatalog::recommended() const
{
    for (const auto &entry : builds) {
        if (!entry.preview) return &entry;
    }
    return nullptr;
}

QUrl optiFineDownloadsUrl()
{
    return QUrl(QStringLiteral("https://optifine.net/downloads"));
}

OptiFineBuild optiFineBuild(const QString &gameVersion, const QString &build, bool preview)
{
    OptiFineBuild result;
    const auto mc = gameVersion.trimmed();
    const auto id = build.trimmed();
    if (!safeToken(mc) || !safeToken(id)) return result;
    result.gameVersion = mc;
    result.build = id;
    result.preview = preview;
    result.fileName = (preview ? QStringLiteral("preview_") : QString())
        + QStringLiteral("OptiFine_") + mc + QLatin1Char('_') + id + QStringLiteral(".jar");
    auto display = QStringLiteral("OptiFine ") + id;
    display.replace(QLatin1Char('_'), QLatin1Char(' '));
    result.displayName = display;
    return result;
}

bool parseOptiFineDownloadsHtml(const QByteArray &html, const QString &gameVersion,
                                OptiFineCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        if (catalog) *catalog = OptiFineCatalog{};
        if (error) *error = message;
        return false;
    };
    if (catalog) *catalog = OptiFineCatalog{};
    const auto mc = gameVersion.trimmed();
    if (!safeToken(mc)) return fail(i18n::text("opti.common.invalid_game_version").arg(gameVersion));
    if (html.isEmpty()) return fail(i18n::text("opti.meta.error.empty_downloads_page"));

    OptiFineCatalog result;
    result.gameVersion = mc;
    const auto page = QString::fromUtf8(html);

    static const QRegularExpression heading(
        QStringLiteral("<h2[^>]*>(.*?)</h2>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression rows(
        QStringLiteral("<tr[^>]*class=['\"][^'\"]*\\bdownloadLine\\b[^'\"]*['\"][^>]*>(.*?)</tr>"),
        QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression headingVersion(
        QStringLiteral("^Minecraft\\s+(\\S+)"), QRegularExpression::CaseInsensitiveOption);

    QVector<QRegularExpressionMatch> matches;
    auto it = heading.globalMatch(page);
    while (it.hasNext()) matches.append(it.next());

    for (int index = 0; index < matches.size(); ++index) {
        const auto title = plainText(matches.at(index).captured(1));
        const auto versionMatch = headingVersion.match(title);
        if (!versionMatch.hasMatch() || versionMatch.captured(1) != mc) continue;
        const auto start = matches.at(index).capturedEnd();
        const auto end = index + 1 < matches.size() ? matches.at(index + 1).capturedStart()
                                                    : page.size();
        const auto section = page.mid(start, end - start);
        auto rowIt = rows.globalMatch(section);
        while (rowIt.hasNext()) {
            const auto row = rowIt.next().captured(1);
            const auto fileName = rowFileName(row);
            if (fileName.isEmpty()) continue;
            const auto nameMatch =
                QRegularExpression(QStringLiteral("^(preview_)?OptiFine_(.+)\\.jar$")).match(fileName);
            if (!nameMatch.hasMatch()) continue;
            const auto remainder = nameMatch.captured(2);
            const auto prefix = mc + QLatin1Char('_');
            if (!remainder.startsWith(prefix)) continue;
            const auto id = remainder.mid(prefix.size());
            if (!safeToken(id)) continue;
            if (result.build(id)) continue;
            const auto display = cellText(row, QStringLiteral("colFile"));
            OptiFineBuild entry;
            entry.gameVersion = mc;
            entry.build = id;
            entry.preview = !nameMatch.captured(1).isEmpty();
            entry.fileName = fileName;
            entry.displayName = display.isEmpty() ? optiFineBuild(mc, id, entry.preview).displayName
                                                  : display;
            if (!entry.isValid()) continue;
            const auto forge = cellText(row, QStringLiteral("colForge"));
            static const QRegularExpression forgePattern(QStringLiteral("^Forge\\s+([A-Za-z0-9._-]+)$"),
                                                         QRegularExpression::CaseInsensitiveOption);
            const auto forgeMatch = forgePattern.match(forge);
            if (forgeMatch.hasMatch()) entry.forgeVersion = forgeMatch.captured(1);
            entry.releaseDate = cellText(row, QStringLiteral("colDate"));
            result.builds.append(entry);
        }
    }

    if (result.builds.isEmpty()) {
        return fail(i18n::text("opti.meta.error.no_builds_for_game")
                        .arg(mc));
    }
    result.loaded = true;
    if (!result.recommended()) {
        result.notes << i18n::text("opti.meta.note.preview_only")
                            .arg(mc);
    }
    if (catalog) *catalog = result;
    if (error) error->clear();
    return true;
}

bool loadOptiFineCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                         const QString &cacheDirectory, OptiFineCatalog *catalog, QString *error)
{
    auto fail = [catalog, error](const QString &message) {
        if (catalog) *catalog = OptiFineCatalog{};
        if (error) *error = message;
        return false;
    };
    if (catalog) *catalog = OptiFineCatalog{};
    const auto mc = gameVersion.trimmed();
    if (!safeToken(mc)) return fail(i18n::text("opti.meta.error.no_game_version"));
    if (!fetch) return fail(i18n::text("opti.meta.error.fetch_not_configured"));

    const auto cacheFile = cacheDirectory.isEmpty()
        ? QString()
        : QDir(cacheDirectory).filePath(QStringLiteral("optifine-downloads.html"));

    QByteArray body;
    QString fetchError;
    bool fetched = false;
    if (fetch(optiFineDownloadsUrl(), &body, &fetchError)) {
        if (body.size() > kMaxDownloadsPageBytes) {
            fetchError = i18n::text("opti.meta.error.response_too_large");
        } else {
            fetched = true;
        }
    }

    if (fetched) {
        OptiFineCatalog parsed;
        QString parseError;
        if (!parseOptiFineDownloadsHtml(body, mc, &parsed, &parseError)) {
            // 页面内容异常时再尝试上次缓存，避免把缓存里完好的目录也一起丢掉。
            const auto cachedBody = readCachedPage(cacheFile);
            if (!cachedBody.isEmpty() && cachedBody != body) {
                OptiFineCatalog fromCache;
                QString cacheError;
                if (parseOptiFineDownloadsHtml(cachedBody, mc, &fromCache, &cacheError)) {
                    fromCache.fromCache = true;
                    fromCache.notes << i18n::text("opti.meta.note.unrecognized_page_using_cache");
                    if (catalog) *catalog = fromCache;
                    if (error) error->clear();
                    return true;
                }
            }
            return fail(i18n::text("opti.meta.error.parse_failed").arg(parseError));
        }
        writeCachedPage(cacheFile, body);
        if (catalog) *catalog = parsed;
        if (error) error->clear();
        return true;
    }

    const auto cachedBody = readCachedPage(cacheFile);
    if (!cachedBody.isEmpty()) {
        OptiFineCatalog parsed;
        QString parseError;
        if (parseOptiFineDownloadsHtml(cachedBody, mc, &parsed, &parseError)) {
            parsed.fromCache = true;
            parsed.notes << i18n::text("opti.meta.note.network_unavailable_using_cache");
            if (catalog) *catalog = parsed;
            if (error) error->clear();
            return true;
        }
    }
    return fail(i18n::text("opti.meta.error.fetch_failed")
                    .arg(fetchError.isEmpty() ? i18n::text("opti.meta.error.request_failed") : fetchError));
}

int optiFineJavaMajorHint(const QString &gameVersion)
{
    // 去掉快照/预发布后缀之外的内容不可解析；OptiFine 只为正式版发布。
    const auto parsed = QVersionNumber::fromString(gameVersion.trimmed());
    if (parsed.isNull() || parsed.segmentCount() < 2) return 0;
    if (parsed >= QVersionNumber(1, 20, 5)) return 21;
    if (parsed >= QVersionNumber(1, 18)) return 17;
    if (parsed >= QVersionNumber(1, 17)) return 16;
    if (parsed >= QVersionNumber(1, 12)) return 8;
    return 0;
}
