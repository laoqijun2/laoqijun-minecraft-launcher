#include "neoforgeinstall.h"

#include "i18n.h"
#include "neoforgemeta.h"
#include "versionmeta.h"
#include "zip.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {

constexpr qint64 kMaxProfileBytes = 8LL * 1024 * 1024;
constexpr int kGpgTimeoutMs = 30 * 1000;

QString tailText(const QByteArray &output, int limit = 1200)
{
    auto text = QString::fromUtf8(output).trimmed();
    if (text.size() > limit) text = text.right(limit);
    return text;
}

bool writeFile(const QString &path, const QByteArray &body, QString *error)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        *error = i18n::text("forge.common.error.mkdir_failed").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size() || !file.commit()) {
        *error = i18n::text("forge.common.error.write_failed").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool parseObject(const QByteArray &body, const QString &label, QJsonObject *object, QString *error)
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(body, &parseError);
    if (!document.isObject()) {
        *error = i18n::text("forge.neoforge.install.error.invalid_installer_json")
                     .arg(label, parseError.errorString());
        return false;
    }
    *object = document.object();
    return true;
}

bool validSha1(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[a-f0-9]{40}$"));
    return pattern.match(value.trimmed().toLower()).hasMatch();
}

// 从安装器内的两份官方配置里收集需要预置的依赖库。安装器实际下载的正是
// version.json 的 libraries 加上 install_profile.json 的 libraries（含处理器工具）。
bool collectInstallerLibraries(const QJsonObject &profileData, const QJsonObject &versionData,
                               QStringList *extraArguments, QVector<DownloadItem> *items,
                               QString *error)
{
    QStringList seen;
    for (const auto &library : {versionData.value(QStringLiteral("libraries")).toArray(),
                                profileData.value(QStringLiteral("libraries")).toArray()}) {
        for (const auto &entry : library) {
            const auto object = entry.toObject();
            const auto name = object.value(QStringLiteral("name")).toString();
            const auto artifact = object.value(QStringLiteral("downloads"))
                                      .toObject()
                                      .value(QStringLiteral("artifact"))
                                      .toObject();
            if (artifact.isEmpty()) continue;
            const auto path = artifact.value(QStringLiteral("path")).toString();
            const auto url = QUrl(artifact.value(QStringLiteral("url")).toString());
            const auto sha1 = artifact.value(QStringLiteral("sha1")).toString().toLower();
            const auto size = artifact.value(QStringLiteral("size")).toInteger(-1);
            if (!mcmeta::safeRelative(path) || path.startsWith(QStringLiteral("versions/"))) {
                *error = i18n::text("forge.neoforge.install.error.invalid_declared_library_path").arg(name, path);
                return false;
            }
            if (seen.contains(path)) continue;
            if (!url.isValid()
                || (url.scheme() != QStringLiteral("https")
                    && url.scheme() != QStringLiteral("http"))
                || !validSha1(sha1) || size < 0) {
                *error = i18n::text("forge.neoforge.install.error.declared_library_unverifiable")
                             .arg(name.isEmpty() ? path : name);
                return false;
            }
            seen << path;
            DownloadItem item;
            item.relativePath = QStringLiteral("libraries/") + path;
            item.url = url;
            item.sha1 = sha1;
            item.size = size;
            item.category = i18n::source("forge.neoforge.install.category.installer_deps");
            item.label = name.isEmpty() ? path : name;
            items->append(item);
        }
    }
    if (items->isEmpty()) {
        *error = i18n::text("forge.neoforge.install.error.no_declared_libraries");
        return false;
    }
    if (extraArguments) *extraArguments << QStringLiteral("--offline");
    return true;
}

bool runGpg(const QString &gpg, const QString &home, const QStringList &arguments,
            QByteArray *output, QString *error)
{
    QProcess process;
    process.setProgram(gpg);
    process.setArguments(QStringList{QStringLiteral("--homedir"), home, QStringLiteral("--batch"),
                                     QStringLiteral("--no-tty"), QStringLiteral("--quiet")}
                         + arguments);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start();
    if (!process.waitForStarted(10000)) {
        *error = i18n::text("forge.neoforge.install.error.gpg_start_failed").arg(process.errorString());
        return false;
    }
    if (!process.waitForFinished(kGpgTimeoutMs)) {
        process.kill();
        process.waitForFinished(3000);
        *error = i18n::text("forge.neoforge.install.error.gpg_timeout");
        return false;
    }
    *output = process.readAll();
    if (process.exitCode() != 0) {
        const auto detail = tailText(*output);
        *error = i18n::text("forge.neoforge.install.error.gpg_exit_code")
                     .arg(process.exitCode())
                     .arg(detail.isEmpty() ? i18n::text("forge.common.no_output") : detail);
        return false;
    }
    return true;
}

} // namespace

bool prepareNeoForgeOfflineInstall(const QString &installerPath, const QString &staging,
                                   const ForgeBuild &build, const ForgeInstallSetup &setup,
                                   ForgeInstallResult *result, QStringList *extraArguments,
                                   QString *error)
{
    auto fail = [result, error](const QString &message) {
        if (result) result->issues << message;
        if (error) *error = message;
        return false;
    };
    if (build.kind != LoaderKind::NeoForge)
        return fail(i18n::text("forge.neoforge.install.error.not_neoforge_build"));
    QByteArray profileBody;
    QByteArray versionBody;
    QString readError;
    bool found = false;
    if (!readZipEntry(installerPath, QStringLiteral("install_profile.json"), &profileBody, &found,
                      &readError) || !found)
        return fail(i18n::text("forge.neoforge.install.error.missing_install_profile")
                        .arg(found ? readError : i18n::text("forge.neoforge.install.error.zip_entry_missing")));
    found = false;
    if (!readZipEntry(installerPath, QStringLiteral("version.json"), &versionBody, &found,
                      &readError) || !found)
        return fail(i18n::text("forge.neoforge.install.error.missing_version_json")
                        .arg(found ? readError : i18n::text("forge.neoforge.install.error.zip_entry_missing")));
    QJsonObject profileData;
    QJsonObject versionData;
    if (!parseObject(profileBody, QStringLiteral("install_profile.json"), &profileData, &readError))
        return fail(readError);
    if (!parseObject(versionBody, QStringLiteral("version.json"), &versionData, &readError))
        return fail(readError);

    // 安装器内声明必须与所选 NeoForge 构建、目标游戏版本严格配对；不配对时在运行前拒绝，
    // 不把另一个游戏版本或 Forge 的安装器当成 NeoForge 安装成功。
    const auto profileVersion = profileData.value(QStringLiteral("version")).toString();
    const auto profileMinecraft = profileData.value(QStringLiteral("minecraft")).toString();
    const auto versionId = versionData.value(QStringLiteral("id")).toString();
    const auto inherits = versionData.value(QStringLiteral("inheritsFrom")).toString();
    if (profileMinecraft != build.gameVersion || inherits != build.gameVersion)
        return fail(i18n::text("forge.neoforge.install.error.installer_game_version_mismatch")
                        .arg(profileMinecraft.isEmpty() ? i18n::text("forge.common.unknown") : profileMinecraft,
                             inherits.isEmpty() ? i18n::text("forge.common.unknown") : inherits,
                             build.gameVersion));
    if (profileVersion != build.fullId || versionId != build.fullId)
        return fail(i18n::text("forge.neoforge.install.error.installer_build_mismatch")
                        .arg(profileVersion.isEmpty() ? i18n::text("forge.common.unknown") : profileVersion,
                             versionId.isEmpty() ? i18n::text("forge.common.unknown") : versionId,
                             build.fullId));
    const auto mainClass = versionData.value(QStringLiteral("mainClass")).toString();
    if (mainClass.isEmpty())
        return fail(i18n::text("forge.neoforge.install.error.installer_profile_missing_main_class"));
    if (versionData.value(QStringLiteral("libraries")).toArray().isEmpty())
        return fail(i18n::text("forge.neoforge.install.error.installer_profile_no_libraries"));

    QVector<DownloadItem> items;
    QString collectError;
    if (!collectInstallerLibraries(profileData, versionData, extraArguments, &items, &collectError))
        return fail(collectError);

    if (setup.progress)
        setup.progress(i18n::text("forge.neoforge.install.status.seeding_libraries")
                           .arg(items.size()));
    // 与安装器下载一致：遵守来源策略；锁定来源缺项时暂停，可重试、使用经校验的本地
    // 补件或仅为该文件临时换源。其他文件与之后的安装继续遵守锁定。
    DownloadOptions options = setup.downloadOptions;
    options.allowSourceSwitch = setup.source.allowsSourceSwitch();
    const auto downloads = downloadFiles(
        items, staging, setup.download, setup.source.preferred,
        [&setup](const DownloadProgress &progress) {
            if (setup.progress)
                setup.progress(i18n::text("forge.neoforge.install.status.seeding_library_progress")
                                   .arg(progress.completed)
                                   .arg(progress.total));
        },
        options);
    if (result) {
        result->seededLibraries = items.size();
        result->downloaded += downloads.downloaded;
        result->reused = downloads.reused;
        result->downloadedOfficial += downloads.downloadedOfficial;
        result->downloadedBmclapi += downloads.downloadedBmclapi;
        result->switched += downloads.switched;
        result->bytes = downloads.reusedBytes + downloads.downloadedBytes;
        result->downloadedBytes += downloads.downloadedBytes;
        result->paused += downloads.paused;
        result->local += downloads.local;
        result->recovered += downloads.recovered;
        result->fileOutcomes += downloads.files;
        result->sourceSummary = downloadSourceSummary(
            result->reused, result->downloadedOfficial, result->downloadedBmclapi,
            result->switched, result->local, result->paused);
    }
    if (!downloads.ok()) {
        if (result) result->issues += downloads.failures;
        if (downloads.paused > 0) {
            QStringList paused;
            for (const auto &file : downloads.files) {
                if (file.paused)
                    paused << i18n::text("forge.common.parenthesized").arg(file.label, file.relativePath);
            }
            return fail(i18n::text("forge.neoforge.install.error.libraries_paused")
                            .arg(downloads.paused)
                            .arg(paused.join(i18n::text("forge.common.comma_separator")))
                            .arg(setup.source.name()));
        }
        return fail(i18n::text("forge.neoforge.install.error.libraries_incomplete")
                        .arg(downloads.error.isEmpty() ? downloads.failures.join(i18n::text("forge.common.semicolon_separator"))
                                                       : downloads.error));
    }
    if (result) {
        result->notes << i18n::text("forge.neoforge.install.note.libraries_seeded")
                             .arg(items.size())
                             .arg(downloads.sourceSummary());
        if (downloads.switched > 0)
            result->notes << i18n::text("forge.neoforge.install.note.libraries_switched")
                                 .arg(downloads.switched);
    }
    if (error) error->clear();
    return true;
}

bool verifyNeoForgedSignature(const QString &installerPath, const QString &signatureArmored,
                              const QString &publicKeyArmored, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    auto gpg = QStandardPaths::findExecutable(QStringLiteral("gpg"));
    if (gpg.isEmpty()) gpg = QStandardPaths::findExecutable(QStringLiteral("gpg2"));
    if (gpg.isEmpty())
        return fail(i18n::text("forge.neoforge.install.error.gpg_missing"));
    QTemporaryDir home;
    if (!home.isValid()) return fail(i18n::text("forge.neoforge.install.error.gpg_home_failed"));
    QFile::setPermissions(home.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                           | QFileDevice::ExeOwner);
    const auto keyFile = home.filePath(QStringLiteral("neoforged-key.asc"));
    const auto sigFile = home.filePath(QStringLiteral("installer.jar.asc"));
    QString writeError;
    if (!writeFile(keyFile, publicKeyArmored.toUtf8(), &writeError)
        || !writeFile(sigFile, signatureArmored.toUtf8(), &writeError))
        return fail(writeError);
    QByteArray output;
    if (!runGpg(gpg, home.path(), QStringList{QStringLiteral("--import"), keyFile}, &output,
                &writeError))
        return fail(i18n::text("forge.neoforge.install.error.gpg_key_import_failed").arg(writeError));
    if (!runGpg(gpg, home.path(),
                QStringList{QStringLiteral("--status-fd"),
                            QStringLiteral("1"), QStringLiteral("--verify"), sigFile,
                            QFileInfo(installerPath).absoluteFilePath()},
                &output, &writeError))
        return fail(i18n::text("forge.neoforge.install.error.signature_verification_failed").arg(writeError));
    const auto status = QString::fromUtf8(output);
    if (!status.contains(QStringLiteral("VALIDSIG ") + neoforgedKeyFingerprint(),
                         Qt::CaseInsensitive))
        return fail(i18n::text("forge.neoforge.install.error.signature_wrong_key")
                        .arg(neoforgedKeyFingerprint()));
    if (error) error->clear();
    return true;
}

bool verifyNeoForgeInstallerSignature(const QString &installerPath, const ForgeBuild &build,
                                      const ForgeInstallSetup &setup,
                                      ForgeInstallResult *result, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (build.kind != LoaderKind::NeoForge)
        return fail(i18n::text("forge.neoforge.install.error.pgp_not_supported"));
    if (!setup.download) return fail(i18n::text("forge.neoforge.install.error.download_not_configured_for_signature"));
    const auto signatureUrl = neoforgeInstallerSignatureUrl(build.installerUrl);
    if (signatureUrl.isEmpty())
        return fail(i18n::text("forge.neoforge.install.error.invalid_installer_url_for_signature"));
    QByteArray armored;
    QStringList failures;
    QString usedSource;
    // 签名属于官方发布内容的镜像：按来源策略选择目标（锁定来源时只问锁定来源）。
    for (const auto &target : downloadTargets(signatureUrl, setup.source.preferred,
                                              i18n::source("forge.neoforge.category.installer_signature"))) {
        if (!setup.source.allows(target.source)) continue;
        QByteArray body;
        QString failure;
        DownloadResume resume;
        DownloadResponse response;
        if (setup.download(target.url, resume, &response, &failure)
            && response.body.size() <= 64 * 1024
            && response.body.contains("-----BEGIN PGP SIGNATURE-----")
            && response.body.contains("-----END PGP SIGNATURE-----")) {
            armored = response.body;
            usedSource = downloadSourceName(target.source);
            break;
        }
        failures << i18n::text("forge.common.source_failure")
                        .arg(downloadSourceName(target.source),
                             failure.isEmpty() ? i18n::text("forge.common.content_unavailable") : failure);
    }
    if (armored.isEmpty()) {
        const auto lockedNote = setup.source.locked()
            ? i18n::text("forge.neoforge.install.error.source_locked_note").arg(setup.source.name())
            : QString();
        return fail(i18n::text("forge.neoforge.install.error.signature_source_unavailable")
                        .arg(failures.join(i18n::text("forge.common.semicolon_separator")),
                             lockedNote));
    }
    const auto key = neoforgedPublicKeyArmored();
    QString verifyError;
    const bool verified = setup.verifyInstallerSignature
        ? setup.verifyInstallerSignature(installerPath, QString::fromUtf8(armored), key,
                                         &verifyError)
        : verifyNeoForgedSignature(installerPath, QString::fromUtf8(armored), key, &verifyError);
    if (!verified)
        return fail(i18n::text("forge.neoforge.install.error.signature_check_failed")
                        .arg(verifyError.isEmpty() ? i18n::text("forge.neoforge.install.error.signature_invalid") : verifyError));
    QFile jar(installerPath);
    if (!jar.open(QIODevice::ReadOnly)) return fail(i18n::text("forge.neoforge.install.error.installer_unreadable"));
    const auto sha1 = QString::fromLatin1(
        QCryptographicHash::hash(jar.readAll(), QCryptographicHash::Sha1).toHex());
    if (result) {
        result->installerSha1 = sha1;
        result->notes << i18n::text("forge.neoforge.install.note.signed_by_official_pgp")
                             .arg(neoforgedKeyFingerprint(), usedSource, sha1);
    }
    if (error) error->clear();
    return true;
}

bool neoforgeProfileReady(const QString &gameRoot, const QString &profileId, QStringList *issues,
                          QString *error)
{
    return forgeProfileReady(gameRoot, profileId, issues, error, LoaderKind::NeoForge);
}
