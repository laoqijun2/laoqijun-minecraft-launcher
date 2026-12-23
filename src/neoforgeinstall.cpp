#include "neoforgeinstall.h"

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
        *error = QStringLiteral("无法建立目录 %1").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size() || !file.commit()) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool parseObject(const QByteArray &body, const QString &label, QJsonObject *object, QString *error)
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(body, &parseError);
    if (!document.isObject()) {
        *error = QStringLiteral("安装器内的 %1 不是有效的 JSON 对象：%2")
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
                *error = QStringLiteral("安装器声明的依赖库路径无效：%1（%2）").arg(name, path);
                return false;
            }
            if (seen.contains(path)) continue;
            if (!url.isValid()
                || (url.scheme() != QStringLiteral("https")
                    && url.scheme() != QStringLiteral("http"))
                || !validSha1(sha1) || size < 0) {
                *error = QStringLiteral("安装器声明的依赖库 %1 缺少可核对的地址、SHA1 或大小，"
                                        "不能在运行前预置")
                             .arg(name.isEmpty() ? path : name);
                return false;
            }
            seen << path;
            DownloadItem item;
            item.relativePath = QStringLiteral("libraries/") + path;
            item.url = url;
            item.sha1 = sha1;
            item.size = size;
            item.category = QStringLiteral("NeoForge 安装器依赖库");
            item.label = name.isEmpty() ? path : name;
            items->append(item);
        }
    }
    if (items->isEmpty()) {
        *error = QStringLiteral("安装器没有声明任何可预置的依赖库，无法离线安装");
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
        *error = QStringLiteral("无法启动 gpg：%1").arg(process.errorString());
        return false;
    }
    if (!process.waitForFinished(kGpgTimeoutMs)) {
        process.kill();
        process.waitForFinished(3000);
        *error = QStringLiteral("gpg 校验超时");
        return false;
    }
    *output = process.readAll();
    if (process.exitCode() != 0) {
        const auto detail = tailText(*output);
        *error = QStringLiteral("gpg 退出码 %1：%2")
                     .arg(process.exitCode())
                     .arg(detail.isEmpty() ? QStringLiteral("没有输出") : detail);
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
        return fail(QStringLiteral("只有 NeoForge 构建需要预置安装器依赖库"));
    QByteArray profileBody;
    QByteArray versionBody;
    QString readError;
    bool found = false;
    if (!readZipEntry(installerPath, QStringLiteral("install_profile.json"), &profileBody, &found,
                      &readError) || !found)
        return fail(QStringLiteral("NeoForge 安装器缺少 install_profile.json：%1")
                        .arg(found ? readError : QStringLiteral("压缩包内没有该条目")));
    found = false;
    if (!readZipEntry(installerPath, QStringLiteral("version.json"), &versionBody, &found,
                      &readError) || !found)
        return fail(QStringLiteral("NeoForge 安装器缺少 version.json：%1")
                        .arg(found ? readError : QStringLiteral("压缩包内没有该条目")));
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
        return fail(QStringLiteral("NeoForge 安装器针对的是 Minecraft %1（version.json 继承 %2），"
                                    "与目标游戏版本 %3 不匹配")
                        .arg(profileMinecraft.isEmpty() ? QStringLiteral("未知") : profileMinecraft,
                             inherits.isEmpty() ? QStringLiteral("未知") : inherits,
                             build.gameVersion));
    if (profileVersion != build.fullId || versionId != build.fullId)
        return fail(QStringLiteral("NeoForge 安装器声明的是 %1 / %2，与所选构建 %3 不匹配")
                        .arg(profileVersion.isEmpty() ? QStringLiteral("未知") : profileVersion,
                             versionId.isEmpty() ? QStringLiteral("未知") : versionId,
                             build.fullId));
    const auto mainClass = versionData.value(QStringLiteral("mainClass")).toString();
    if (mainClass.isEmpty())
        return fail(QStringLiteral("NeoForge 安装器内的版本描述缺少主类"));
    if (versionData.value(QStringLiteral("libraries")).toArray().isEmpty())
        return fail(QStringLiteral("NeoForge 安装器内的版本描述没有依赖库"));

    QVector<DownloadItem> items;
    QString collectError;
    if (!collectInstallerLibraries(profileData, versionData, extraArguments, &items, &collectError))
        return fail(collectError);

    if (setup.progress)
        setup.progress(QStringLiteral("正在按安装器声明预置 %1 个 NeoForge 依赖库…")
                           .arg(items.size()));
    // 与安装器下载一致：遵守来源策略；锁定来源缺项时暂停，可重试、使用经校验的本地
    // 补件或仅为该文件临时换源。其他文件与之后的安装继续遵守锁定。
    DownloadOptions options = setup.downloadOptions;
    options.allowSourceSwitch = setup.source.allowsSourceSwitch();
    const auto downloads = downloadFiles(
        items, staging, setup.download, setup.source.preferred,
        [&setup](const DownloadProgress &progress) {
            if (setup.progress)
                setup.progress(QStringLiteral("预置 NeoForge 安装器依赖库 %1/%2")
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
                    paused << QStringLiteral("%1（%2）").arg(file.label, file.relativePath);
            }
            return fail(QStringLiteral("%1 个 NeoForge 安装器依赖库因锁定来源缺项暂停：%2。可重试、"
                                       "为暂停文件选择经 SHA1 校验的本地补件，或仅为该文件临时改用"
                                       "另一来源；其他文件与之后的安装仍遵守%3锁定")
                            .arg(downloads.paused)
                            .arg(paused.join(QStringLiteral("，")))
                            .arg(setup.source.name()));
        }
        return fail(QStringLiteral("NeoForge 安装器声明的依赖库未能全部取得并校验：%1。已校验的文件"
                                   "保留在暂存目录，重试只补缺失项")
                        .arg(downloads.error.isEmpty() ? downloads.failures.join(QStringLiteral("；"))
                                                       : downloads.error));
    }
    if (result) {
        result->notes << QStringLiteral("NeoForge 安装器声明 %1 个依赖库，已由启动器按所选来源预置并"
                                        "通过 SHA1 校验（%2）")
                             .arg(items.size())
                             .arg(downloads.sourceSummary());
        if (downloads.switched > 0)
            result->notes << QStringLiteral("预置依赖库中有 %1 个文件自动换源（仅为选定文件，"
                                            "其他文件仍遵守锁定）")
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
        return fail(QStringLiteral("系统没有 GnuPG（gpg），无法核对 NeoForged 官方签名；请改用可访问"
                                   "官方 Maven 的网络或安装 GnuPG 后重试"));
    QTemporaryDir home;
    if (!home.isValid()) return fail(QStringLiteral("无法建立临时的 GnuPG 主目录"));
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
        return fail(QStringLiteral("无法导入内置的 NeoForged 公钥：%1").arg(writeError));
    if (!runGpg(gpg, home.path(),
                QStringList{QStringLiteral("--status-fd"),
                            QStringLiteral("1"), QStringLiteral("--verify"), sigFile,
                            QFileInfo(installerPath).absoluteFilePath()},
                &output, &writeError))
        return fail(QStringLiteral("NeoForged 官方签名校验失败：%1").arg(writeError));
    const auto status = QString::fromUtf8(output);
    if (!status.contains(QStringLiteral("VALIDSIG ") + neoforgedKeyFingerprint(),
                         Qt::CaseInsensitive))
        return fail(QStringLiteral("NeoForged 官方签名不是由内置公钥签出的（需要 %1）")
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
        return fail(QStringLiteral("只有 NeoForge 安装器支持官方 PGP 签名校验"));
    if (!setup.download) return fail(QStringLiteral("未配置下载实现，无法取得官方签名"));
    const auto signatureUrl = neoforgeInstallerSignatureUrl(build.installerUrl);
    if (signatureUrl.isEmpty())
        return fail(QStringLiteral("NeoForge 安装器地址无效，无法取得官方签名"));
    QByteArray armored;
    QStringList failures;
    QString usedSource;
    // 签名属于官方发布内容的镜像：按来源策略选择目标（锁定来源时只问锁定来源）。
    for (const auto &target : downloadTargets(signatureUrl, setup.source.preferred,
                                              QStringLiteral("NeoForge 安装器签名"))) {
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
        failures << QStringLiteral("%1：%2")
                        .arg(downloadSourceName(target.source),
                             failure.isEmpty() ? QStringLiteral("内容不可用") : failure);
    }
    if (armored.isEmpty()) {
        return fail(QStringLiteral("无法获取 NeoForge 官方安装器签名（%1）；官方 SHA1 也不可用，"
                                   "不能验证安装器来源%2")
                        .arg(failures.join(QStringLiteral("；")),
                             setup.source.locked()
                                 ? QStringLiteral("（当前锁定") + setup.source.name()
                                       + QStringLiteral("，未向其他来源请求）")
                                 : QString()));
    }
    const auto key = neoforgedPublicKeyArmored();
    QString verifyError;
    const bool verified = setup.verifyInstallerSignature
        ? setup.verifyInstallerSignature(installerPath, QString::fromUtf8(armored), key,
                                         &verifyError)
        : verifyNeoForgedSignature(installerPath, QString::fromUtf8(armored), key, &verifyError);
    if (!verified)
        return fail(QStringLiteral("NeoForge 官方签名校验未通过：%1")
                        .arg(verifyError.isEmpty() ? QStringLiteral("签名无效") : verifyError));
    QFile jar(installerPath);
    if (!jar.open(QIODevice::ReadOnly)) return fail(QStringLiteral("无法读取已下载的安装器"));
    const auto sha1 = QString::fromLatin1(
        QCryptographicHash::hash(jar.readAll(), QCryptographicHash::Sha1).toHex());
    if (result) {
        result->installerSha1 = sha1;
        result->notes << QStringLiteral("官方 SHA1 不可用；已用 NeoForged 官方 PGP 签名核对安装器"
                                        "（公钥 %1，签名来自%2；安装器 SHA1 %3）")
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
