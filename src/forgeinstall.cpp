#include "forgeinstall.h"

#include "i18n.h"
#include "install.h"
#include "java.h"
#include "loader.h"
#include "neoforgeinstall.h"
#include "neoforgemeta.h"
#include "versionmeta.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QSet>
#include <QCryptographicHash>

namespace {

constexpr int kInstallerTimeoutMs = 20 * 60 * 1000;
constexpr int kOutputTailBytes = 64 * 1024;
constexpr int kErrorTailBytes = 4000;

bool safeProfileId(const QString &id)
{
    if (id.isEmpty() || id.size() > 160) return false;
    for (const auto ch : id) {
        const auto c = ch.toLatin1();
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!allowed) return false;
    }
    return !id.contains(QStringLiteral("..")) && !id.startsWith(QLatin1Char('-'));
}

QString timestampKey()
{
    return QString::number(QDateTime::currentMSecsSinceEpoch());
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

bool copyFile(const QString &source, const QString &target, QString *error)
{
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
        *error = i18n::text("forge.common.error.mkdir_failed").arg(QFileInfo(target).absolutePath());
        return false;
    }
    QFile::remove(target);
    if (!QFile::copy(source, target)) {
        *error = i18n::text("forge.install.error.copy_failed").arg(source, target);
        return false;
    }
    return true;
}

bool sha1OfFile(const QString &path, QByteArray *sha1)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha1);
    if (!hash.addData(&file)) return false;
    *sha1 = hash.result().toHex();
    return true;
}

QString tailText(const QByteArray &output, int limit)
{
    auto text = QString::fromUtf8(output).trimmed();
    if (text.size() > limit) text = text.right(limit);
    return text;
}

void addIssue(QStringList *issues, const QString &text)
{
    if (!issues->contains(text)) issues->append(text);
}

// Forge 的版本描述继承原版：主类被替换、依赖库追加、启动参数按层追加。
// 这里只核对 Forge 安装器应当写出的结构，启动时的合并由版本描述读取方负责。
bool verifyForgeLayer(const QString &profilePath, const QString &expectedGameVersion,
                      const QString &librariesRoot, QJsonObject *profile, QStringList *issues)
{
    QJsonObject data;
    QString readError;
    if (!mcmeta::readObject(profilePath, &data, &readError)) {
        addIssue(issues, readError);
        return false;
    }
    if (profile) *profile = data;
    if (data.value(QStringLiteral("mainClass")).toString().trimmed().isEmpty())
        addIssue(issues, i18n::text("forge.install.issue.missing_main_class"));
    const auto inherits = data.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits.isEmpty())
        addIssue(issues, i18n::text("forge.install.issue.forge_no_inherits"));
    else if (!expectedGameVersion.isEmpty() && inherits != expectedGameVersion)
        addIssue(issues, i18n::text("forge.install.issue.inherits_mismatch")
                             .arg(inherits, expectedGameVersion));
    const auto arguments = data.value(QStringLiteral("arguments")).toObject();
    if (!arguments.value(QStringLiteral("game")).isArray()
        || !arguments.value(QStringLiteral("jvm")).isArray())
        addIssue(issues, i18n::text("forge.install.issue.missing_launch_arguments"));
    const auto libraries = data.value(QStringLiteral("libraries")).toArray();
    if (libraries.isEmpty())
        addIssue(issues, i18n::text("forge.install.issue.no_libraries"));
    for (const auto &entry : libraries) {
        const auto library = entry.toObject();
        if (!mcmeta::appliesToThisPlatform(library)) continue;
        const auto artifact = library.value(QStringLiteral("downloads")).toObject()
                                  .value(QStringLiteral("artifact")).toObject();
        const auto path = artifact.value(QStringLiteral("path")).toString();
        if (path.isEmpty() || !mcmeta::safeRelative(path)) {
            addIssue(issues, i18n::text("forge.install.issue.invalid_library_path")
                                 .arg(library.value(QStringLiteral("name")).toString()));
            continue;
        }
        const auto full = QDir(librariesRoot).filePath(path);
        if (!QFileInfo(full).isFile()) {
            addIssue(issues, i18n::text("forge.install.issue.missing_library").arg(path));
            continue;
        }
        if (!fileMatches(full, artifact.value(QStringLiteral("sha1")).toString(),
                         artifact.value(QStringLiteral("size")).toInteger(-1)))
            addIssue(issues, i18n::text("forge.install.issue.library_hash_mismatch").arg(path));
    }
    return issues->isEmpty();
}

QString stagingVersionDirectory(const QString &staging)
{
    return QDir(staging).filePath(QStringLiteral("versions"));
}

// 官方安装器要求目标目录里已有一个启动器配置，否则拒绝安装。
QByteArray launcherProfileMarker()
{
    return QByteArrayLiteral("{\"profiles\":{},\"settings\":{},\"version\":3}\n");
}

bool promoteStagedVersion(const QString &staging, const QString &gameRoot,
                          const QString &profileId, LoaderKind kind, QString *error)
{
    QDir root(gameRoot);
    const auto markerDir = root.filePath(QStringLiteral(".launcher/")
                                         + loaderKindKey(kind));
    if (!QDir().mkpath(markerDir)) {
        *error = i18n::text("forge.install.error.marker_dir_failed").arg(markerDir);
        return false;
    }
    const auto marker = QDir(markerDir).filePath(profileId + QStringLiteral(".promoting"));

    const auto stagedVersion = QDir(staging).filePath(QStringLiteral("versions/") + profileId);
    const auto stagedLibraries = QDir(staging).filePath(QStringLiteral("libraries"));
    const auto targetVersion = root.filePath(QStringLiteral("versions/") + profileId);
    const auto targetLibraries = root.filePath(QStringLiteral("libraries"));

    // 发布前先核对全部共享依赖库：已存在且 SHA1 相同才复用，SHA1 不同则视为
    // 冲突。发现任何冲突时一个文件都不动，现有实例保持可用；不能只比大小，
    // 同大小不同内容同样会破坏已有加载器实例。
    struct StagedLibrary {
        QString relative;
        QByteArray sha1;
        qint64 size = -1;
        bool reuse = false;
    };
    QVector<StagedLibrary> stagedFiles;
    QSet<QString> seen;
    if (QFileInfo(stagedLibraries).isDir()) {
        QDirIterator it(stagedLibraries, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const auto relative = QDir(stagedLibraries).relativeFilePath(it.filePath());
            if (relative.isEmpty() || !mcmeta::safeRelative(relative)) {
                *error = i18n::text("forge.install.error.invalid_staged_library_path").arg(relative);
                return false;
            }
            if (seen.contains(relative)) continue;
            seen.insert(relative);
            const auto source = QDir(stagedLibraries).filePath(relative);
            QByteArray expected;
            if (!sha1OfFile(source, &expected)) {
                *error = i18n::text("forge.install.error.staged_library_unreadable").arg(relative);
                return false;
            }
            const auto target = QDir(targetLibraries).filePath(relative);
            bool reuse = false;
            if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
                if (!QFileInfo(target).isFile()) {
                    *error = i18n::text("forge.install.error.shared_library_not_regular")
                                 .arg(relative);
                    return false;
                }
                QByteArray actual;
                if (!sha1OfFile(target, &actual)
                    || actual.compare(expected, Qt::CaseInsensitive) != 0) {
                    *error = i18n::text("forge.install.error.shared_library_conflict").arg(relative);
                    return false;
                }
                reuse = true;
            }
            stagedFiles.append(StagedLibrary{relative, expected, QFileInfo(source).size(), reuse});
        }
    }

    if (!writeFile(marker, QByteArray::number(QDateTime::currentMSecsSinceEpoch()), error))
        return false;

    // 版本目录整体替换：旧目录先移到安装标记目录，发布失败时恢复。
    QString backup;
    QDir().mkpath(root.filePath(QStringLiteral("versions")));
    if (QFileInfo(targetVersion).exists()) {
        backup = QDir(markerDir).filePath(profileId + QStringLiteral(".old-") + timestampKey());
        if (!QDir().rename(targetVersion, backup)) {
            QFile::remove(marker);
            *error = i18n::text("forge.install.error.replace_version_dir_failed").arg(targetVersion);
            return false;
        }
    }
    if (!QDir().rename(stagedVersion, targetVersion)) {
        if (!backup.isEmpty()) QDir().rename(backup, targetVersion);
        QFile::remove(marker);
        *error = i18n::text("forge.install.error.publish_version_dir_failed").arg(targetVersion);
        return false;
    }

    QString moveError;
    QStringList published;
    for (const auto &library : stagedFiles) {
        const auto source = QDir(stagedLibraries).filePath(library.relative);
        const auto target = QDir(targetLibraries).filePath(library.relative);
        if (library.reuse) {
            // 预检后内容又被改动时同样不能覆盖未知库；保持旧库并安全失败。
            if (!fileMatches(target, QString::fromLatin1(library.sha1), library.size)) {
                moveError = i18n::text("forge.install.error.shared_library_conflict")
                                .arg(library.relative);
                break;
            }
            QFile::remove(source);
            continue;
        }
        if (!QDir().mkpath(QFileInfo(target).absolutePath())
            || !QFile::rename(source, target)) {
            moveError = i18n::text("forge.install.error.publish_library_failed").arg(library.relative);
            break;
        }
        published << library.relative;
        if (!fileMatches(target, QString::fromLatin1(library.sha1), library.size)) {
            moveError = i18n::text("forge.install.error.published_library_hash_mismatch").arg(library.relative);
            break;
        }
    }
    if (!moveError.isEmpty()) {
        // 撤销本次已发布的库（移回暂存目录，旧库从未被覆盖），恢复旧版本目录，
        // 再清理标记。旧 Forge/NeoForge 版本及其依赖保持不变，仍可启动。
        for (auto it = published.crbegin(); it != published.crend(); ++it) {
            const auto source = QDir(stagedLibraries).filePath(*it);
            const auto target = QDir(targetLibraries).filePath(*it);
            if (!QFileInfo::exists(target)) continue;
            if (!QDir().mkpath(QFileInfo(source).absolutePath())
                || !QFile::rename(target, source))
                QFile::remove(target);
        }
        QDir(targetVersion).removeRecursively();
        if (!backup.isEmpty()) QDir().rename(backup, targetVersion);
        QFile::remove(marker);
        *error = moveError;
        return false;
    }
    // 全部库已发布并校验通过，旧的版本目录备份现在才可以删除。
    if (!backup.isEmpty()) QDir(backup).removeRecursively();
    QFile::remove(marker);
    return true;
}

} // namespace

QString defaultForgeStagingRoot(const QString &gameRoot, const QString &mavenVersion,
                                LoaderKind kind)
{
    return QDir(gameRoot).filePath(QStringLiteral(".launcher/") + loaderKindKey(kind)
                                   + QStringLiteral("-staging/") + mavenVersion);
}

ForgeInstallerRunner forgeProcessRunner()
{
    return [](const QString &javaExecutable, const QString &installerJar,
              const QString &stagingDirectory, const QStringList &extraArguments,
              const std::function<void(const QString &)> &phase) -> ForgeInstallerRun {
        ForgeInstallerRun run;
        run.workingDirectory = stagingDirectory;
        QProcess process;
        process.setProgram(javaExecutable);
        process.setArguments(QStringList{QStringLiteral("-jar"), installerJar,
                                         QStringLiteral("--installClient"), stagingDirectory}
                             + extraArguments);
        process.setWorkingDirectory(stagingDirectory);
        process.setProcessChannelMode(QProcess::MergedChannels);
        if (phase) phase(i18n::text("forge.install.status.running_installer"));
        process.start();
        if (!process.waitForStarted(15000)) {
            run.started = false;
            run.error = process.errorString();
            return run;
        }
        QByteArray output;
        QElapsedTimer timer;
        timer.start();
        QString lastLine;
        while (process.state() != QProcess::NotRunning) {
            if (timer.elapsed() > kInstallerTimeoutMs) {
                process.kill();
                process.waitForFinished(5000);
                output += process.readAllStandardOutput();
                run.exitCode = -1;
                run.output = output.right(kOutputTailBytes);
                run.error = i18n::text("forge.install.error.installer_timeout")
                                .arg(kInstallerTimeoutMs / 60000);
                return run;
            }
            process.waitForFinished(500);
            output += process.readAllStandardOutput();
            if (output.size() > 2 * kOutputTailBytes) output = output.right(kOutputTailBytes);
            const auto newline = output.lastIndexOf('\n');
            if (newline > 0 && phase) {
                const auto start = output.lastIndexOf('\n', newline - 1);
                const auto line = QString::fromUtf8(output.mid(start + 1, newline - start - 1))
                                      .trimmed();
                if (!line.isEmpty() && line != lastLine && line.size() < 200) {
                    lastLine = line;
                    phase(i18n::text("forge.install.status.installer_line").arg(line));
                }
            }
        }
        output += process.readAllStandardOutput();
        run.exitCode = process.exitCode();
        run.output = output.right(kOutputTailBytes);
        return run;
    };
}

bool installForgeBuild(const ForgeBuild &build, const ForgeInstallSetup &setup,
                       ForgeInstallResult *result, QString *error)
{
    auto fail = [result, error](const QString &message) {
        result->ok = false;
        result->error = message;
        if (error) *error = message;
        return false;
    };
    *result = ForgeInstallResult{};
    if (error) error->clear();

    if (build.kind != LoaderKind::Forge && build.kind != LoaderKind::NeoForge)
        return fail(i18n::text("forge.install.error.not_forge_or_neoforge_build"));
    const auto family = loaderKindName(build.kind);
    if (!build.isValid()) return fail(i18n::text("forge.install.error.build_incomplete").arg(family));
    if (!build.modernInstaller)
        return fail(i18n::text("forge.install.error.legacy_installer_unverified")
                        .arg(family, build.mavenVersion));
    if (!forgeInstallerUrlTrusted(build.installerUrl, build.kind, build.gameVersion))
        return fail(i18n::text("forge.install.error.untrusted_installer_url")
                        .arg(family, build.installerUrl.toString()));
    QString sha1Error;
    const auto declaredSha1 = parseForgeInstallerSha1(build.installerSha1.toLatin1(), &sha1Error);
    if (declaredSha1.isEmpty() && build.kind == LoaderKind::Forge)
        return fail(i18n::text("forge.install.error.missing_sha1")
                        .arg(family, sha1Error));
    if (declaredSha1.isEmpty() && !build.installerSha1.trimmed().isEmpty())
        return fail(i18n::text("forge.install.error.invalid_sha1")
                        .arg(family, sha1Error));
    if (setup.gameRoot.isEmpty()) return fail(i18n::text("forge.common.error.game_root_missing"));
    if (!setup.download) return fail(i18n::text("forge.common.no_download"));

    const QDir root(setup.gameRoot);
    const auto vanillaJson = root.filePath(QStringLiteral("versions/") + build.gameVersion
                                           + QLatin1Char('/') + build.gameVersion
                                           + QStringLiteral(".json"));
    const auto vanillaJar = root.filePath(QStringLiteral("versions/") + build.gameVersion
                                          + QLatin1Char('/') + build.gameVersion
                                          + QStringLiteral(".jar"));
    if (!QFileInfo(vanillaJson).isFile())
        return fail(i18n::text("forge.install.error.vanilla_profile_missing")
                        .arg(family, build.gameVersion, vanillaJson));
    if (!QFileInfo(vanillaJar).isFile())
        return fail(i18n::text("forge.install.error.vanilla_client_missing")
                        .arg(family, build.gameVersion, vanillaJar));
    {
        QJsonObject vanilla;
        QString vanillaError;
        if (!mcmeta::readObject(vanillaJson, &vanilla, &vanillaError))
            return fail(i18n::text("forge.install.error.vanilla_profile_unusable").arg(vanillaError));
        if (vanilla.value(QStringLiteral("id")).toString() != build.gameVersion)
            return fail(i18n::text("forge.install.error.vanilla_version_mismatch")
                            .arg(vanillaJson));
    }

    int javaMajor = setup.javaMajor;
    if (javaMajor <= 0) {
        QString javaError;
        const auto runtime = inspectJava(setup.javaExecutable, &javaError);
        if (!runtime.isValid())
            return fail(i18n::text("forge.install.error.java_runtime_unavailable")
                            .arg(setup.javaExecutable, javaError));
        javaMajor = runtime.major;
    }
    if (build.requiredJavaMajor > 0) {
        JavaRuntime runtime;
        runtime.major = javaMajor;
        runtime.executable = setup.javaExecutable;
        if (!javaSatisfies(runtime, build.requiredJavaMajor))
            return fail(i18n::text("forge.install.error.java_version_unsatisfied")
                            .arg(family, build.mavenVersion)
                            .arg(build.requiredJavaMajor)
                            .arg(javaMajor));
    }

    const auto staging = setup.stagingRoot.isEmpty()
        ? defaultForgeStagingRoot(setup.gameRoot, build.mavenVersion, build.kind)
        : setup.stagingRoot;
    result->stagingDirectory = staging;
    if (QFileInfo(staging).exists() && !QDir(staging).removeRecursively())
        return fail(i18n::text("forge.install.error.staging_cleanup_failed").arg(staging));
    QString writeError;
    const auto stagedVanilla = QDir(staging).filePath(QStringLiteral("versions/")
                                                     + build.gameVersion);
    if (!copyFile(vanillaJson, QDir(stagedVanilla).filePath(build.gameVersion
                                                           + QStringLiteral(".json")),
                  &writeError))
        return fail(writeError);
    if (!copyFile(vanillaJar, QDir(stagedVanilla).filePath(build.gameVersion
                                                          + QStringLiteral(".jar")),
                  &writeError))
        return fail(writeError);
    if (!writeFile(QDir(staging).filePath(QStringLiteral("launcher_profiles.json")),
                   launcherProfileMarker(), &writeError))
        return fail(writeError);

    const auto cacheDirectory = setup.cacheDirectory.isEmpty()
        ? root.filePath(QStringLiteral(".launcher/cache"))
        : setup.cacheDirectory;
    if (!QDir().mkpath(cacheDirectory))
        return fail(i18n::text("forge.install.error.cache_dir_failed").arg(cacheDirectory));
    DownloadItem installer;
    const auto artifact = build.kind == LoaderKind::NeoForge
        ? neoforgeArtifact(build.gameVersion)
        : QStringLiteral("forge");
    installer.relativePath = artifact + QLatin1Char('-') + build.mavenVersion
        + QStringLiteral("-installer.jar");
    installer.url = build.installerUrl;
    installer.sha1 = declaredSha1;
    installer.category = i18n::source("forge.category.installer").arg(family);
    installer.label = i18n::text("forge.install.download.label_official_installer").arg(family, build.mavenVersion);
    DownloadOptions options = setup.downloadOptions;
    options.allowSourceSwitch = setup.source.allowsSourceSwitch();
    const auto downloads = downloadFiles({installer}, cacheDirectory, setup.download,
                                         setup.source.preferred, {}, options);
    result->fileOutcomes = downloads.files;
    result->paused = downloads.paused;
    result->local = downloads.local;
    result->recovered = downloads.recovered;
    result->switched = downloads.switched;
    result->downloadedOfficial = downloads.downloadedOfficial;
    result->downloadedBmclapi = downloads.downloadedBmclapi;
    result->downloadedBytes = downloads.downloadedBytes;
    if (!downloads.ok()) {
        result->issues = downloads.failures;
        if (downloads.paused > 0) {
            QStringList paused;
            for (const auto &file : downloads.files) {
                if (file.paused)
                    paused << i18n::text("forge.common.parenthesized").arg(file.label, file.relativePath);
            }
            return fail(i18n::text("forge.install.error.installer_paused")
                            .arg(family, paused.join(i18n::text("forge.common.comma_separator")), setup.source.name()));
        }
        return fail(i18n::text("forge.install.error.installer_download_failed")
                        .arg(family,
                             downloads.error.isEmpty()
                                 ? downloads.failures.join(i18n::text("forge.common.semicolon_separator"))
                                 : downloads.error));
    }
    const auto installerPath = QDir(cacheDirectory).filePath(installer.relativePath);
    result->installerPath = installerPath;
    result->installerSha1 = declaredSha1;
    if (!declaredSha1.isEmpty()) {
        if (!fileMatches(installerPath, declaredSha1, -1))
            return fail(i18n::text("forge.install.error.installer_hash_mismatch").arg(family));
    } else {
        // NeoForge 官方 .sha1 不可得（BMCLAPI 未同步校验值）：用官方 .asc 与内置
        // NeoForged 公钥核对安装器本身；不通过就停止，不运行来源不明的安装器。
        QString signatureError;
        if (!verifyNeoForgeInstallerSignature(installerPath, build, setup, result,
                                              &signatureError))
            return fail(signatureError);
    }

    QStringList extraArguments;
    if (build.kind == LoaderKind::NeoForge) {
        QString prepareError;
        if (!prepareNeoForgeOfflineInstall(installerPath, staging, build, setup, result,
                                           &extraArguments, &prepareError))
            return fail(prepareError);
    }

    const auto runner = setup.runInstaller ? setup.runInstaller : forgeProcessRunner();
    const auto executed = runner(setup.javaExecutable, installerPath, staging, extraArguments,
                                 setup.progress ? setup.progress : [](const QString &) {});
    result->installerExitCode = executed.exitCode;
    result->installerOutput = executed.output.trimmed();
    if (!executed.started) {
        return fail(i18n::text("forge.install.error.installer_start_failed")
                        .arg(family,
                             executed.error.isEmpty() ? i18n::text("forge.install.error.process_not_created")
                                                      : executed.error));
    }
    if (executed.exitCode != 0) {
        auto detail = tailText(executed.output, kErrorTailBytes);
        if (executed.output.contains("invalid outputs")
            && executed.output.contains("Expected:")) {
            detail += i18n::text("forge.install.error.classic_zlib_hint");
        }
        return fail(i18n::text("forge.install.error.installer_failed")
                        .arg(family)
                        .arg(executed.exitCode)
                        .arg(detail.isEmpty() ? i18n::text("forge.common.no_output") : detail));
    }

    // 核对安装器的产物：只看暂存目录，发布之前任何缺项都不能算安装完成。
    const auto stagedVersions = stagingVersionDirectory(staging);
    const auto entries = QDir(stagedVersions).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QString profileId;
    for (const auto &name : entries) {
        if (name == build.gameVersion) continue;
        if (profileId.isEmpty()) profileId = name;
        else return fail(i18n::text("forge.install.error.multiple_version_dirs"));
    }
    if (profileId.isEmpty() || !safeProfileId(profileId))
        return fail(i18n::text("forge.install.error.no_version_dir").arg(family));
    result->profileId = profileId;
    result->versionDirectory = root.filePath(QStringLiteral("versions/") + profileId);

    const auto stagedProfile = QDir(stagedVersions).filePath(profileId + QLatin1Char('/')
                                                             + profileId
                                                             + QStringLiteral(".json"));
    QStringList issues;
    QJsonObject stagedJson;
    if (!verifyForgeLayer(stagedProfile, build.gameVersion,
                          QDir(staging).filePath(QStringLiteral("libraries")), &stagedJson,
                          &issues)) {
        result->issues = issues;
        return fail(i18n::text("forge.install.error.incomplete_output")
                        .arg(issues.join(i18n::text("forge.common.semicolon_separator"))));
    }
    if (stagedJson.value(QStringLiteral("id")).toString() != profileId) {
        result->issues << i18n::text("forge.install.issue.profile_id_mismatch");
        return fail(i18n::text("forge.install.error.profile_id_mismatch"));
    }
    if (!promoteStagedVersion(staging, setup.gameRoot, profileId, build.kind, &writeError)) {
        result->issues << writeError;
        return fail(writeError);
    }
    QDir(staging).removeRecursively();
    const auto stagingParent = QFileInfo(staging).absolutePath();
    if (QDir(stagingParent).isEmpty()) QDir().rmdir(stagingParent);
    const auto markerDir = root.filePath(QStringLiteral(".launcher/") + loaderKindKey(build.kind));
    if (QDir(markerDir).isEmpty()) QDir().rmdir(markerDir);

    result->notes << i18n::text("forge.install.note.installed")
                         .arg(family, build.mavenVersion, profileId);
    result->notes << i18n::text("forge.install.note.installer_invocation")
                         .arg(build.installerUrl.toString(),
                              extraArguments.isEmpty()
                                  ? QString()
                                  : QLatin1Char(' ') + extraArguments.join(QLatin1Char(' ')));
    result->notes << i18n::text("forge.install.note.isolated_write");
    result->ok = true;
    if (error) error->clear();
    return true;
}

bool forgeProfileReady(const QString &gameRoot, const QString &profileId, QStringList *issues,
                       QString *error, LoaderKind kind)
{
    if (issues) issues->clear();
    if (error) error->clear();
    auto bad = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    const auto family = loaderKindName(kind);
    if (gameRoot.isEmpty()) return bad(i18n::text("forge.install.error.game_root_missing"));
    if (!safeProfileId(profileId))
        return bad(i18n::text("forge.install.error.invalid_profile_id").arg(family, profileId));
    const QDir root(gameRoot);
    const auto marker = root.filePath(QStringLiteral(".launcher/") + loaderKindKey(kind)
                                      + QLatin1Char('/') + profileId
                                      + QStringLiteral(".promoting"));
    if (QFileInfo::exists(marker)) {
        if (issues) issues->append(i18n::text("forge.install.issue.previous_install_interrupted")
                                       .arg(family));
        return bad(i18n::text("forge.install.error.previous_install_incomplete").arg(family));
    }
    const auto profilePath = root.filePath(QStringLiteral("versions/") + profileId + QLatin1Char('/')
                                           + profileId + QStringLiteral(".json"));
    if (!QFileInfo(profilePath).isFile()) {
        if (issues) issues->append(i18n::text("forge.install.issue.missing_profile").arg(family, profilePath));
        return bad(i18n::text("forge.install.error.missing_profile").arg(family));
    }
    QJsonObject profile;
    QStringList found;
    verifyForgeLayer(profilePath, QString(), root.filePath(QStringLiteral("libraries")), &profile,
                     &found);
    for (const auto &issue : found)
        if (issues) issues->append(issue);
    const auto inherits = profile.value(QStringLiteral("inheritsFrom")).toString();
    if (inherits.isEmpty()) {
        if (issues) issues->append(i18n::text("forge.install.issue.no_inherits").arg(family));
    } else if (!safeProfileId(inherits)) {
        if (issues) issues->append(i18n::text("forge.install.issue.invalid_inherits").arg(inherits));
    } else {
        const auto parent = root.filePath(QStringLiteral("versions/") + inherits + QLatin1Char('/')
                                          + inherits + QStringLiteral(".json"));
        if (!QFileInfo(parent).isFile())
            if (issues) issues->append(i18n::text("forge.install.issue.missing_parent_profile").arg(inherits));
    }
    if (issues && !issues->isEmpty()) return bad(issues->first());
    return true;
}

namespace {

// 安装器类加载器的安装清单：官方安装器本身与它随后自行下载/预置的依赖。安装器与
// 声明库的大小在取到安装器内配置前不可预知，清单如实标注未知，不虚构预计下载量。
void appendForgePlan(InstallPlan *plan, const ForgeBuild &build)
{
    if (!plan) return;
    const auto family = loaderKindName(build.kind);
    InstallCategory installer;
    installer.name = i18n::source("forge.category.installer").arg(family);
    installer.count = 1;
    installer.bytes = -1;
    plan->categories.append(installer);
    if (build.requiredJavaMajor > 0)
        plan->notes << i18n::text("forge.install.plan.note_java_required")
                           .arg(family, build.mavenVersion)
                           .arg(build.requiredJavaMajor);
    else
        plan->notes << i18n::text("forge.install.plan.note_java_undeclared")
                           .arg(family, build.mavenVersion);
    if (build.kind == LoaderKind::NeoForge)
        plan->notes << i18n::text("forge.install.plan.note_neoforge");
    else
        plan->notes << i18n::text("forge.install.plan.note_forge");
}

LoaderBuild toLoaderBuild(const ForgeBuild &build, const QString &gameRoot)
{
    LoaderBuild result;
    result.kind = build.kind;
    result.gameVersion = build.gameVersion;
    result.build = build.build;
    result.mavenVersion = build.mavenVersion;
    result.fullId = build.fullId;
    result.versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + build.fullId);
    result.requiredJavaMajor = build.requiredJavaMajor;
    result.installerUrl = build.installerUrl;
    result.installerSha1 = build.installerSha1;
    result.installerSize = -1;
    result.notes = build.notes;
    return result;
}

} // namespace

LoaderCatalog forgeLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                 const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::Forge;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::Forge);
    ForgeCatalog forge;
    QString error;
    if (!loadForgeCatalog(gameVersion, fetch, cache.directory, &forge, &error)) {
        catalog.error = error;
        return catalog;
    }
    catalog.loaded = true;
    catalog.fromCache = forge.fromCache;
    catalog.notes = forge.notes;
    if (!forge.recommendedBuild.isEmpty())
        catalog.notes << i18n::text("forge.install.note.recommended_build").arg(forge.recommendedBuild);
    for (const auto &build : forge.builds) {
        LoaderCatalogEntry entry;
        entry.build = build.build;
        entry.stable = build.recommended;
        entry.recommended = build.recommended;
        entry.requiredJavaMajor = build.requiredJavaMajor;
        catalog.entries.append(entry);
    }
    if (catalog.entries.isEmpty()) catalog.error = i18n::text("forge.install.error.no_forge_builds");
    return catalog;
}

bool resolveForgeLoaderBuild(const LoaderSelection &selection, const CatalogVersion &baseVersion,
                             const CatalogFetch &fetch, const CatalogCache &cache,
                             const QString &gameRoot, const QString &reuseRoot, InstallPlan *plan,
                             LoaderBuild *build, QString *error)
{
    Q_UNUSED(reuseRoot);
    auto fail = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (selection.kind != LoaderKind::Forge) return fail(i18n::text("forge.install.error.not_forge_selection"));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id))
        return fail(i18n::text("forge.install.error.unsafe_game_version_path").arg(baseVersion.id));
    if (gameRoot.isEmpty()) return fail(i18n::text("forge.common.error.game_root_missing"));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));

    ForgeCatalog forge;
    QString errorText;
    if (!loadForgeCatalog(baseVersion.id, fetch, cache.directory, &forge, &errorText))
        return fail(errorText);

    auto wanted = selection.build.trimmed();
    if (wanted.isEmpty()) wanted = forge.recommendedBuild;
    if (wanted.startsWith(baseVersion.id + QLatin1Char('-')))
        wanted = wanted.mid(baseVersion.id.size() + 1);
    const ForgeBuild *chosen = wanted.isEmpty() ? nullptr : forge.build(wanted);
    if (!chosen && wanted.isEmpty() && !forge.builds.isEmpty()) chosen = &forge.builds.first();
    if (!chosen) {
        QStringList available;
        for (const auto &entry : forge.builds) available << entry.build;
        return fail(i18n::text("forge.install.error.forge_build_unavailable")
                        .arg(baseVersion.id, wanted, available.join(i18n::text("forge.common.list_separator"))));
    }
    QString sha1;
    if (!fetchForgeInstallerSha1(chosen->installerUrl, fetch, &sha1, &errorText))
        return fail(errorText);

    auto resolved = toLoaderBuild(*chosen, gameRoot);
    resolved.installerSha1 = sha1;
    if (plan && plan->javaMajor > 0) {
        resolved.requiredJavaMajor = plan->javaMajor;
        resolved.notes << i18n::text("forge.install.note.java_required_from_vanilla")
                              .arg(baseVersion.id)
                              .arg(plan->javaMajor);
    } else if (resolved.requiredJavaMajor > 0) {
        resolved.notes << i18n::text("forge.install.note.forge_requires_java")
                              .arg(chosen->mavenVersion)
                              .arg(resolved.requiredJavaMajor);
    }
    if (build) *build = resolved;
    appendForgePlan(plan, *chosen);
    if (error) error->clear();
    return true;
}

LoaderCatalog neoforgeLoaderCatalog(const QString &gameVersion, const CatalogFetch &fetch,
                                    const CatalogCache &cache)
{
    LoaderCatalog catalog;
    catalog.kind = LoaderKind::NeoForge;
    catalog.gameVersion = gameVersion;
    catalog.familyName = loaderKindName(LoaderKind::NeoForge);
    ForgeCatalog forge;
    QString error;
    if (!loadNeoForgeCatalog(gameVersion, fetch, cache.directory, &forge, &error)) {
        catalog.error = error;
        return catalog;
    }
    catalog.loaded = true;
    catalog.fromCache = forge.fromCache;
    catalog.notes = forge.notes;
    for (const auto &build : forge.builds) {
        LoaderCatalogEntry entry;
        entry.build = build.build;
        const bool prerelease = build.build.contains(QLatin1Char('-'))
            || build.build.contains(QLatin1Char('+'));
        entry.stable = !prerelease;
        entry.recommended = build.recommended;
        entry.requiredJavaMajor = build.requiredJavaMajor;
        catalog.entries.append(entry);
    }
    if (catalog.entries.isEmpty()) catalog.error = i18n::text("forge.install.error.no_neoforge_builds");
    return catalog;
}

bool resolveNeoForgeLoaderBuild(const LoaderSelection &selection,
                                const CatalogVersion &baseVersion, const CatalogFetch &fetch,
                                const CatalogCache &cache, const QString &gameRoot,
                                const QString &reuseRoot, InstallPlan *plan, LoaderBuild *build,
                                QString *error)
{
    Q_UNUSED(reuseRoot);
    auto fail = [build, error](const QString &message) {
        if (build) {
            build->error = message;
            build->kind = LoaderKind::None;
        }
        if (error) *error = message;
        return false;
    };
    if (selection.kind != LoaderKind::NeoForge)
        return fail(i18n::text("forge.install.error.not_neoforge_selection"));
    if (baseVersion.id.isEmpty() || !mcmeta::safeRelative(baseVersion.id))
        return fail(i18n::text("forge.install.error.unsafe_game_version_path").arg(baseVersion.id));
    if (gameRoot.isEmpty()) return fail(i18n::text("forge.common.error.game_root_missing"));
    if (!fetch) return fail(i18n::text("forge.common.no_fetch"));

    ForgeCatalog forge;
    QString errorText;
    if (!loadNeoForgeCatalog(baseVersion.id, fetch, cache.directory, &forge, &errorText))
        return fail(errorText);

    auto wanted = selection.build.trimmed();
    if (wanted.isEmpty()) wanted = forge.recommendedBuild;
    QString normalized;
    if (!wanted.isEmpty()) {
        normalized = neoforgeMavenVersion(baseVersion.id, wanted, &errorText);
        if (normalized.isEmpty()) return fail(errorText);
    }
    const ForgeBuild *chosen = nullptr;
    if (!normalized.isEmpty()) {
        for (const auto &entry : forge.builds) {
            if (entry.mavenVersion == normalized) {
                chosen = &entry;
                break;
            }
        }
    }
    if (!chosen && normalized.isEmpty() && !forge.builds.isEmpty()) chosen = &forge.builds.first();
    if (!chosen) {
        QStringList available;
        for (const auto &entry : forge.builds) available << entry.build;
        return fail(i18n::text("forge.install.error.neoforge_build_unavailable")
                        .arg(baseVersion.id, wanted, available.join(i18n::text("forge.common.list_separator"))));
    }

    // 官方校验值优先；BMCLAPI 没有同步 NeoForge 的 .sha1，取不到时核对官方 .asc 签名，
    // 签名也不可用才拒绝。两者都指向 NeoForged 官方发布，不会退回 Forge 的校验地址。
    QString sha1;
    QString sha1Error;
    bool signatureAvailable = false;
    if (!fetchNeoForgeInstallerSha1(chosen->installerUrl, fetch, &sha1, &sha1Error)) {
        QByteArray armored;
        QString signatureError;
        if (!fetchNeoForgeInstallerSignature(chosen->installerUrl, fetch, &armored,
                                             &signatureError))
            return fail(i18n::text("forge.install.error.neoforge_source_verification_failed")
                            .arg(sha1Error, signatureError));
        signatureAvailable = true;
        sha1.clear();
    }

    auto resolved = toLoaderBuild(*chosen, gameRoot);
    resolved.installerSha1 = sha1;
    resolved.kind = LoaderKind::NeoForge;
    if (signatureAvailable)
        resolved.notes << i18n::text("forge.install.note.neoforge_sha1_unavailable")
                              .arg(sha1Error);
    else
        resolved.notes << i18n::text("forge.install.note.neoforge_sha1_obtained").arg(sha1);
    if (plan && plan->javaMajor > 0) {
        resolved.requiredJavaMajor = plan->javaMajor;
        resolved.notes << i18n::text("forge.install.note.java_required_from_vanilla")
                              .arg(baseVersion.id)
                              .arg(plan->javaMajor);
    } else if (resolved.requiredJavaMajor > 0) {
        resolved.notes << i18n::text("forge.install.note.neoforge_requires_java")
                              .arg(chosen->mavenVersion)
                              .arg(resolved.requiredJavaMajor);
    } else {
        resolved.notes << i18n::text("forge.install.note.neoforge_java_from_vanilla")
                              .arg(chosen->mavenVersion, baseVersion.id);
    }
    if (build) *build = resolved;
    appendForgePlan(plan, *chosen);
    if (error) error->clear();
    return true;
}

bool installForgeLoaderBuild(const LoaderBuild &build, const LoaderInstallContext &context,
                             LoaderInstallResult *result, QString *error)
{
    LoaderInstallResult local;
    if (!result) result = &local;
    *result = LoaderInstallResult{};
    result->build = build;
    auto fail = [result, error](const QString &message) {
        result->ok = false;
        result->error = message;
        if (error) *error = message;
        return false;
    };
    if (build.kind != LoaderKind::Forge && build.kind != LoaderKind::NeoForge)
        return fail(i18n::text("forge.install.error.not_forge_or_neoforge_build_short"));
    const auto family = loaderKindName(build.kind);
    if (context.gameRoot.isEmpty())
        return fail(i18n::text("forge.common.error.game_root_missing"));
    if (!context.download) return fail(i18n::text("forge.common.no_download"));
    // 构建种类必须与该家族的官方 Maven 安装器地址一致；在“已安装可复用”捷径之前
    // 核对，避免种类与地址不匹配的构建借已有版本目录绕过检查（23 的防伪回归）。
    if (!forgeInstallerUrlTrusted(build.installerUrl, build.kind, build.gameVersion))
        return fail(i18n::text("forge.install.error.untrusted_installer_url")
                        .arg(family, build.installerUrl.toString()));

    // 已经安装且核对通过的 Forge 版本无需重复运行官方安装器：重试/组合安装时复用
    // 现有版本目录与依赖库，避免重复下载与再次安装。
    {
        QStringList issues;
        QString readyError;
        if (forgeProfileReady(context.gameRoot, build.fullId, &issues, &readyError,
                              build.kind)) {
            result->ok = true;
            result->versionDirectory = build.versionDirectory;
            result->files = 0;
            result->notes << i18n::text("forge.install.note.reused_installed")
                                 .arg(build.fullId);
            if (error) error->clear();
            return true;
        }
    }

    ForgeBuild forge;
    forge.kind = build.kind;
    forge.gameVersion = build.gameVersion;
    forge.build = build.build;
    if (!build.mavenVersion.isEmpty()) {
        forge.mavenVersion = build.mavenVersion;
    } else if (build.kind == LoaderKind::NeoForge) {
        QString normalizeError;
        forge.mavenVersion = neoforgeMavenVersion(build.gameVersion, build.build, &normalizeError);
        if (forge.mavenVersion.isEmpty())
            return fail(normalizeError.isEmpty()
                            ? i18n::text("forge.install.error.neoforge_build_mismatch")
                            : normalizeError);
    } else {
        forge.mavenVersion = build.gameVersion + QLatin1Char('-') + build.build;
    }
    forge.fullId = build.fullId;
    forge.installerUrl = build.installerUrl;
    forge.installerSha1 = build.installerSha1;
    forge.requiredJavaMajor = build.requiredJavaMajor > 0
        ? build.requiredJavaMajor
        : (build.kind == LoaderKind::NeoForge ? neoforgeJavaMajorHint(build.gameVersion)
                                              : forgeJavaMajorHint(build.gameVersion));
    forge.modernInstaller = build.kind == LoaderKind::NeoForge
        ? true
        : forgeUsesModernInstaller(build.gameVersion);
    forge.notes = build.notes;

    ForgeInstallSetup setup;
    setup.gameRoot = context.gameRoot;
    setup.stagingRoot = context.stagingRoot;
    setup.javaExecutable = context.javaExecutable;
    setup.javaMajor = context.javaMajor;
    setup.download = context.download;
    // 28 的组合测试注入 context.forgeRunner；23 的 Forge/NeoForge 测试注入
    // context.runInstaller；两者都走同一个官方安装器进程接缝。
    setup.runInstaller = context.forgeRunner
        ? context.forgeRunner
        : (context.runInstaller ? context.runInstaller : context.forgeInstaller);
    setup.source = context.source;
    setup.downloadOptions = context.downloadOptions;
    setup.verifyInstallerSignature = context.verifyInstallerSignature;
    if (context.phase) {
        setup.progress = context.phase;
    } else if (context.progress) {
        const auto progress = context.progress;
        setup.progress = [progress](const QString &phase) {
            DownloadProgress snapshot;
            snapshot.current = phase;
            progress(snapshot);
        };
    }
    ForgeInstallResult installed;
    QString installError;
    if (!installForgeBuild(forge, setup, &installed, &installError)) {
        result->installerOutput = installed.installerOutput;
        result->installerExitCode = installed.installerExitCode;
        result->notes = installed.notes;
        result->failures = installed.issues;
        // 暂停/恢复信息透传给安装结果：界面据此列出暂停的安装器并提供本地补件或临时换源。
        result->fileOutcomes = installed.fileOutcomes;
        result->paused = installed.paused;
        result->local = installed.local;
        result->recovered = installed.recovered;
        result->switched = installed.switched;
        result->downloadedOfficial = installed.downloadedOfficial;
        result->downloadedBmclapi = installed.downloadedBmclapi;
        result->downloadedBytes = installed.downloadedBytes;
        result->bytes = installed.downloadedBytes;
        return fail(installError);
    }
    result->ok = true;
    result->versionDirectory = installed.versionDirectory;
    result->installerOutput = installed.installerOutput;
    result->installerExitCode = installed.installerExitCode;
    result->notes = installed.notes;
    // 版本描述（1 个）+ 启动器预置并发布的安装器依赖库；Forge 的依赖由安装器自行下载，
    // 沿用原来的 1 个文件计数。
    result->files = 1 + installed.seededLibraries;
    result->downloaded = installed.downloaded;
    result->reused = installed.reused;
    result->fileOutcomes = installed.fileOutcomes;
    result->local = installed.local;
    result->recovered = installed.recovered;
    result->paused = installed.paused;
    result->switched = installed.switched;
    result->downloadedOfficial = installed.downloadedOfficial;
    result->downloadedBmclapi = installed.downloadedBmclapi;
    result->downloadedBytes = installed.downloadedBytes;
    result->bytes = installed.bytes;
    result->sourceSummary = installed.sourceSummary;
    result->notes << i18n::text("forge.install.note.installer_runs_automatically")
                         .arg(family);
    if (build.kind == LoaderKind::NeoForge)
        result->notes << i18n::text("forge.install.note.neoforge_offline_verified");
    if (error) error->clear();
    return true;
}
