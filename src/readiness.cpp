#include "readiness.h"
#include "i18n.h"

#include "gameruntime.h"
#include "legacy.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtConcurrentRun>

namespace {
QJsonObject metadata(const QString &path, Readiness &result)
{
    QJsonObject object;
    QString error;
    if (!mcmeta::readObject(path, &object, &error)) result.issues << error;
    return object;
}

QString selectVersion(const QString &path, Readiness &result)
{
    const QFileInfo target(QDir::fromNativeSeparators(path));
    if (path.isEmpty() || !target.exists()) {
        result.issues << i18n::text("runtime.readiness.error.select_game_dir");
        return {};
    }
    if (target.isFile()) {
        if (target.fileName() == target.dir().dirName() + ".json")
            return target.absolutePath();
        result.issues << i18n::text("runtime.readiness.error.select_version_json");
        return {};
    }
    QDir dir(target.absoluteFilePath());
    if (dir.exists(dir.dirName() + ".json")) return dir.absolutePath();
    if (dir.dirName() != "versions" && !dir.cd("versions")) {
        result.issues << i18n::text("runtime.readiness.error.version_description_missing");
        return {};
    }
    const auto subdirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const auto &name : subdirs) {
        if (dir.exists(name + '/' + name + ".json")) result.versionChoices << dir.filePath(name);
    }
    if (result.versionChoices.size() == 1) return result.versionChoices.takeFirst();
    if (result.versionChoices.isEmpty())
        result.issues << i18n::text("runtime.readiness.error.no_recognizable_version");
    else
        result.issues << i18n::text("runtime.readiness.error.multiple_versions")
                             .arg(QFileInfo(result.versionChoices.first()).fileName());
    return {};
}

int javaMajor(const QString &reported)
{
    // Oracle and Mojang Java 8 runtimes report 1.8.0_202; later releases report 17.0.21.1.
    const auto parts = reported.split('.');
    if (parts.size() > 1 && parts.first() == "1") return parts.at(1).toInt();
    return parts.first().toInt();
}

void checkJava(const QString &path, int required, const GameRuntimePlan &plan, Readiness &result,
               bool verifyJava)
{
    QFileInfo executable(path);
#ifdef Q_OS_WIN
    const QStringList names = {"java.exe", "javaw.exe"};
#else
    const QStringList names = {"java"};
#endif
    if (executable.isDir()) executable.setFile(QDir(path), "bin/" + names.first());
    if (path.isEmpty() || !executable.isFile() || !executable.isExecutable()
        || !names.contains(executable.fileName().toLower())) {
        result.issues << i18n::text("runtime.readiness.error.select_java");
        return;
    }
    const QDir bin = QFileInfo(executable.canonicalFilePath()).dir();
    result.javaExecutable = executable.absoluteFilePath();
    QFile release(bin.filePath("../release"));
    QString javaArch;
    if (QFileInfo(release).isFile() && release.size() <= 1024 * 1024 && release.open(QIODevice::ReadOnly)) {
        while (!release.atEnd()) {
            auto line = release.readLine().trimmed();
            const auto value = QString::fromUtf8(line.mid(line.indexOf('=') + 1).replace("\"", ""));
            if (line.startsWith("JAVA_VERSION="))
                result.javaVersion = value;
            if (line.startsWith("OS_ARCH="))
                javaArch = mcmeta::architecture(value);
        }
    }
    if (result.javaVersion.isEmpty()) {
        result.issues << i18n::text("runtime.readiness.error.java_release_unreadable");
        return;
    }
    result.javaArchitecture = javaArch;
    // Mojang 的官方 Java 17 Linux release 没有 OS_ARCH：用可执行文件头补足架构。
    if (result.javaArchitecture.isEmpty())
        result.javaArchitecture = mcmeta::executableArchitecture(result.javaExecutable);
    const int major = javaMajor(result.javaVersion);
    // Java 8 games need Java 8 itself; Java 16+ games also run on newer runtimes.
    const bool matches = required == 8 ? major == 8 : major >= required;
    if (required > 0 && !matches) {
        if (verifyJava)
            result.issues << i18n::text("runtime.readiness.error.java_version_required").arg(required).arg(result.javaVersion);
        else
            result.notes << i18n::text("runtime.readiness.note.java_version_check_skipped")
                                .arg(required).arg(result.javaVersion);
    }
    // release 没有 OS_ARCH 时已从可执行文件头补足（见上）；无法识别时不算已核验。
    if (!plan.usable()) return;
    const auto target = plan.gameArchitecture;
    if (plan.translated) {
        // 整套转译必须确认 Java 也是 x86_64：未知架构不能当成已核对。
        if (result.javaArchitecture.isEmpty())
            result.issues << i18n::text("runtime.error.java_arch_x86_64_unconfirmed");
        else if (result.javaArchitecture != QStringLiteral("x86_64"))
            result.issues << i18n::text("runtime.readiness.error.translated_java_arch_mismatch")
                                 .arg(result.javaArchitecture);
    } else if (result.javaArchitecture.isEmpty()) {
        result.notes << i18n::text("runtime.readiness.note.java_arch_unverified");
    } else if (result.javaArchitecture != target) {
        // ADR 0002 / 工单 19：明确架构不符时启动前就失败，不再只是提示。
        result.issues << i18n::text("runtime.error.java_arch_mismatch")
                             .arg(target, result.javaArchitecture);
    }
}

class FileCheck {
public:
    FileCheck(Readiness &report, QPromise<Readiness> &promise, bool verifyGame)
        : result(report), job(promise), verifyGame(verifyGame) {}

    bool verify(const QString &path, const QJsonObject &meta, const QString &name)
    {
        QFile input(path);
        if (!QFileInfo(path).isFile() || !input.open(QIODevice::ReadOnly)) {
            result.issues << i18n::text("runtime.readiness.error.missing_or_unreadable").arg(name);
            return false;
        }
        // 关闭游戏完整性校验：只保留最低启动条件（文件存在且可读），不读内容、不核对大小与校验值。
        if (!verifyGame) return true;
        const qint64 expectedSize = meta.value("size").toInteger(-1);
        // 未声明大小（例如从兼容库表补齐的文件）时只要求文件非空。
        if (expectedSize >= 0 ? input.size() != expectedSize : input.size() == 0) {
            result.issues << i18n::text("runtime.readiness.error.file_size_mismatch").arg(name);
            return false;
        }
        const auto expected = meta.value("sha1").toString(meta.value("hash").toString());
        if (!expected.isEmpty()) {
            QCryptographicHash digest(QCryptographicHash::Sha1);
            while (!input.atEnd()) {
                if (job.isCanceled()) return false;
                const auto bytes = input.read(256 * 1024);
                if (bytes.isEmpty()) {
                    result.issues << i18n::text("runtime.readiness.error.read_interrupted").arg(name);
                    return false;
                }
                digest.addData(bytes);
            }
            if (digest.result().toHex() != expected.toLatin1()) {
                result.issues << i18n::text("runtime.readiness.error.content_check_failed").arg(name);
                return false;
            }
        }
        return true;
    }

    void dependencies(const QDir &root, const QJsonObject &data, const LibrarySelection &selection)
    {
        for (const auto &entry : selection.libraries) {
            if (job.isCanceled()) return;
            if (!mcmeta::safeRelative(entry.path)) {
                result.issues << i18n::text("runtime.error.invalid_library_path").arg(entry.path);
                continue;
            }
            const QJsonObject file{{QStringLiteral("sha1"), entry.sha1},
                                   {QStringLiteral("size"), entry.size}};
            // 同时给出库名与文件名：玩家能对应到声明，也能找到具体缺失的文件。
            const auto label = entry.name.isEmpty()
                ? entry.path
                : i18n::text("runtime.readiness.library_label").arg(entry.name, entry.path);
            verify(root.filePath("libraries/" + entry.path), file, label);
        }
        if (data.contains("logging")) {
            const auto file = data.value("logging").toObject().value("client").toObject().value("file").toObject();
            const auto name = file.value("id").toString();
            if (mcmeta::safeRelative(name) && !name.contains('/'))
                verify(root.filePath("assets/log_configs/" + name), file, name);
            else
                result.issues << i18n::text("runtime.readiness.error.invalid_logging_file_name");
        }
        const auto index = data.value("assetIndex").toObject();
        const auto id = index.value("id").toString();
        if (!mcmeta::safeRelative(id) || id.contains('/')) {
            result.issues << i18n::text("runtime.readiness.error.invalid_asset_index_id");
            return;
        }
        const auto name = id + ".json";
        const auto path = root.filePath("assets/indexes/" + name);
        if (!verify(path, index, name)) return;
        const auto indexData = metadata(path, result);
        const auto objects = indexData.value("objects").toObject();
        if (objects.isEmpty()) result.issues << i18n::text("runtime.readiness.error.asset_index_no_objects").arg(name);
        if (legacy::virtualAssets(indexData))
            result.notes << i18n::text("runtime.readiness.note.legacy_virtual_assets")
                              .arg(id);
        else if (legacy::mappedResources(indexData))
            result.notes << i18n::text("runtime.readiness.note.legacy_mapped_resources");
        static const QRegularExpression validHash("^[a-f0-9]{40}$");
        for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
            if (job.isCanceled()) return;
            const auto file = it.value().toObject();
            const auto hash = file.value("hash").toString();
            if (!validHash.match(hash).hasMatch()) {
                result.issues << i18n::text("runtime.readiness.error.invalid_asset_hash").arg(it.key());
                continue;
            }
            verify(root.filePath("assets/objects/" + hash.left(2) + '/' + hash), file, it.key());
        }
    }

private:
    Readiness &result;
    QPromise<Readiness> &job;
    bool verifyGame = true;
};
}

QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath)
{
    return checkLocalGame(gamePath, javaPath, RuntimeEnvironment::detected(), ReadinessOptions{});
}

QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath, const ReadinessOptions &options)
{
    return checkLocalGame(gamePath, javaPath, RuntimeEnvironment::detected(), options);
}

QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath,
                                  const RuntimeEnvironment &environment)
{
    return checkLocalGame(gamePath, javaPath, environment, ReadinessOptions{});
}

QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath,
                                  const RuntimeEnvironment &environment,
                                  const ReadinessOptions &options)
{
    return QtConcurrent::run([gamePath, javaPath, environment, options](QPromise<Readiness> &job) {
        Readiness result;
        const auto selected = selectVersion(gamePath, result);
        if (selected.isEmpty()) {
            job.addResult(result);
            return;
        }
        const QDir version(selected);
        mcmeta::LayeredVersion layered;
        QString layeredError;
        if (!mcmeta::resolveVersion(version.absolutePath(), &layered, &layeredError)) {
            result.issues << layeredError;
            job.addResult(result);
            return;
        }
        const auto data = layered.data;
        result.version = layered.baseId;
        result.loaderName = layered.loaderName;
        result.loaderVersion = layered.loaderVersion;
        result.loaderProfile = layered.layered ? layered.data.value("id").toString() : QString();
        result.baseVersionDirectory = layered.baseDirectory;
        result.layered = layered.layered;
        result.versionDirectory = version.absolutePath();
        result.gameRoot = mcmeta::gameRootFor(version.absolutePath());
        const bool legacyFormat = legacy::usesLegacyArguments(data);
        int required = data.value("javaVersion").toObject().value("majorVersion").toInt();
        if (required < 1) {
            const auto fallback = legacy::javaFallback(data);
            if (fallback.applicable) {
                required = fallback.major;
                result.notes << fallback.basis;
            }
        }
        const auto client = data.value("downloads").toObject().value("client").toObject();
        const auto arguments = data.value("arguments").toObject();
        const bool modernArguments =
            arguments.value("game").isArray() && arguments.value("jvm").isArray();
        // 顺序：resolveVersion（已在上方）→ planGameRuntime → selectLibraries → Java。
        // 游戏运行架构是 Java、依赖库与原生库共同的核对基准。
        const auto plan = planGameRuntime(data, environment);
        result.gameArchitecture = plan.gameArchitecture;
        result.translated = plan.translated;
        result.runtimeChoice = gameRuntimeChoiceName(plan.choice);
        result.notes << plan.notes;
        for (const auto &missing : plan.missing) result.issues << missing;
        for (const auto &problem : plan.libraries.problems) result.issues << problem;
        if (result.gameRoot.isEmpty())
            result.issues << i18n::text("runtime.error.game_root_unknown");
        // 分层解析用目录名推导原版标识，但版本描述自身的 id 仍必须存在：元数据被
        // 截断或损坏时不能因为目录名有效就报告就绪。
        const auto metadataId = data.value(QStringLiteral("id")).toString();
        if (metadataId.trimmed().isEmpty())
            result.issues << i18n::text("runtime.readiness.error.version_id_missing");
        else if (!mcmeta::safeRelative(metadataId))
            result.issues << i18n::text("runtime.readiness.error.version_id_invalid");
        if (result.version.isEmpty() || data.value("mainClass").toString().isEmpty() || client.isEmpty()
            || (!modernArguments && !legacyFormat)
            || data.value("libraries").toArray().isEmpty() || required < 1)
            result.issues << i18n::text("runtime.readiness.error.version_incomplete");
        if (legacyFormat)
            result.notes << i18n::text("runtime.readiness.note.legacy_arguments");
        if (!result.issues.isEmpty()) {
            job.addResult(result);
            return;
        }
        checkJava(javaPath, required, plan, result, options.verifyJava);
        if (!options.verifyGame)
            result.notes << i18n::text("runtime.readiness.note.game_verification_skipped");
        FileCheck files(result, job, options.verifyGame);
        const auto baseJarName = QFileInfo(layered.baseDirectory).fileName();
        files.verify(layered.baseDirectory + '/' + baseJarName + ".jar", client,
                     baseJarName + ".jar");
        if (!result.gameRoot.isEmpty())
            files.dependencies(QDir(result.gameRoot), data, plan.libraries);
        if (!result.loaderVersion.isEmpty()) {
            result.notes << i18n::text("runtime.readiness.note.loader_included")
                                .arg(result.loaderName, result.loaderVersion,
                                     result.loaderProfile);
        }
        job.addResult(result);
    });
}
