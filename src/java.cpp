#include "java.h"

#include "legacy.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QPair>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QtConcurrentRun>

#include <filesystem>

namespace {

constexpr qint64 kMaxJsonBytes = 32LL * 1024 * 1024;
const QString markerName = QStringLiteral(".launcher-runtime.json");

QString safeName(QString value)
{
    static const QRegularExpression invalid(QStringLiteral("[^A-Za-z0-9._-]"));
    value.replace(invalid, QStringLiteral("_"));
    while (value.startsWith(QLatin1Char('.'))) value.remove(0, 1);
    return value.isEmpty() ? QStringLiteral("runtime") : value.left(80);
}

bool readRelease(const QString &directory, QString *version, QString *architecture)
{
    QFile file(QDir(directory).filePath(QStringLiteral("release")));
    if (!QFileInfo(file).isFile() || QFileInfo(file).size() > 1024 * 1024 || !file.open(QIODevice::ReadOnly))
        return false;
    while (!file.atEnd()) {
        const auto line = file.readLine().trimmed();
        const auto value = QString::fromUtf8(line.mid(line.indexOf('=') + 1).replace("\"", ""));
        if (line.startsWith("JAVA_VERSION=")) *version = value;
        if (line.startsWith("OS_ARCH=")) *architecture = mcmeta::architecture(value);
    }
    return !version->isEmpty();
}

QString javaExecutableIn(const QString &binDirectory)
{
#ifdef Q_OS_WIN
    const QStringList names = {QStringLiteral("java.exe"), QStringLiteral("javaw.exe")};
#else
    const QStringList names = {QStringLiteral("java")};
#endif
    for (const auto &name : names) {
        const auto path = QDir(binDirectory).filePath(name);
        if (QFileInfo(path).isFile()) return QFileInfo(path).absoluteFilePath();
    }
    return {};
}

QString markerComponent(const QString &directory)
{
    QFile file(QDir(directory).filePath(markerName));
    if (!QFileInfo(file).isFile() || file.size() > 64 * 1024 || !file.open(QIODevice::ReadOnly))
        return {};
    const auto document = QJsonDocument::fromJson(file.readAll());
    return document.object().value(QStringLiteral("component")).toString();
}

bool parseManifest(const QByteArray &body, QVector<DownloadItem> *items, QStringList *directories,
                   QVector<QPair<QString, QString>> *links, QSet<QString> *executables,
                   QString *error)
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(body, &parseError);
    if (!document.isObject()) {
        *error = QStringLiteral("无法解析 Java 运行时清单：%1").arg(parseError.errorString());
        return false;
    }
    const auto files = document.object().value(QStringLiteral("files")).toObject();
    if (files.isEmpty()) {
        *error = QStringLiteral("Java 运行时清单没有文件列表");
        return false;
    }
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        const auto path = it.key();
        const auto entry = it.value().toObject();
        const auto type = entry.value(QStringLiteral("type")).toString();
        if (!mcmeta::safeRelative(path)) {
            *error = QStringLiteral("运行时清单中的路径无效：%1").arg(path);
            return false;
        }
        if (type == QStringLiteral("directory")) {
            directories->append(path);
            continue;
        }
        if (type == QStringLiteral("link")) {
            const auto target = entry.value(QStringLiteral("target")).toString();
            if (target.isEmpty() || target.startsWith(QLatin1Char('/'))
                || QDir::isAbsolutePath(target)) {
                *error = QStringLiteral("运行时链接目标无效：%1").arg(path);
                return false;
            }
            links->append(qMakePair(path, target));
            continue;
        }
        if (type != QStringLiteral("file")) {
            *error = QStringLiteral("运行时清单包含未知类型 %1：%2").arg(type, path);
            return false;
        }
        // 原始（未压缩）下载项免去 lzma 解压依赖；清单没有 raw 项时无法准备该文件。
        const auto raw = entry.value(QStringLiteral("downloads")).toObject()
                             .value(QStringLiteral("raw")).toObject();
        const auto url = QUrl(raw.value(QStringLiteral("url")).toString());
        if (url.isEmpty()) {
            *error = QStringLiteral("运行时文件 %1 没有可下载的原始文件").arg(path);
            return false;
        }
        DownloadItem item;
        item.relativePath = path;
        item.url = url;
        item.sha1 = raw.value(QStringLiteral("sha1")).toString();
        item.size = raw.value(QStringLiteral("size")).toInteger(-1);
        item.category = QStringLiteral("Java 运行时");
        item.label = path;
        items->append(item);
        if (entry.value(QStringLiteral("executable")).toBool())
            executables->insert(path);
    }
    return true;
}

// 运行时清单按来源策略取得：自动模式缺包时改用另一来源；锁定模式只问锁定来源，
// 缺项时把恢复动作带回，不向未授权来源发出请求。
DownloadMetadata downloadJson(const QUrl &url, const DownloadSourcePolicy &policy,
                              const DownloadFetch &fetch, bool allowOtherSource,
                              const DownloadCancelPtr &cancel = {})
{
    const DownloadJsonFetch jsonFetch = [fetch, cancel](const QUrl &target, QByteArray *body,
                                                        QString *error) {
        DownloadResponse response;
        DownloadResume resume;
        resume.cancel = cancel;
        if (!fetch(target, resume, &response, error)) return false;
        if (response.body.size() > kMaxJsonBytes) {
            *error = QStringLiteral("运行时清单过大");
            return false;
        }
        *body = response.body;
        return true;
    };
    MetadataPrefetchItem request;
    request.official = url;
    request.category = QStringLiteral("Java 运行时清单");
    request.maxBytes = kMaxJsonBytes;
    request.allowOtherSource = allowOtherSource;
    MetadataPrefetchOptions options;
    options.concurrency = 1;
    options.retries = 1;
    options.retryDelayMs = 200;
    options.rateLimitDelayMs = 600;
    options.cancel = cancel;
    return downloadMetadataBatch({request}, policy, jsonFetch, options).items.first();
}

} // namespace

QString javaRuntimesUrl()
{
    return QStringLiteral(
        "https://launchermeta.mojang.com/v1/products/java-runtime/"
        "2ec0cc96c44e5a76b9c8b7c39df7210883d12871/all.json");
}

QString javaPlatformKey(const QString &platform, const QString &architecture, QString *error)
{
    const auto os = platform.toLower();
    const auto arch = mcmeta::architecture(architecture);
    QString key;
    if (os == QStringLiteral("linux")) {
        if (arch == QStringLiteral("x86_64")) key = QStringLiteral("linux");
        else if (arch == QStringLiteral("x86")) key = QStringLiteral("linux-i386");
    } else if (os == QStringLiteral("osx") || os == QStringLiteral("macos")
               || os == QStringLiteral("mac")) {
        if (arch == QStringLiteral("x86_64")) key = QStringLiteral("mac-os");
        else if (arch == QStringLiteral("arm64")) key = QStringLiteral("mac-os-arm64");
    } else if (os == QStringLiteral("windows")) {
        if (arch == QStringLiteral("x86_64")) key = QStringLiteral("windows-x64");
        else if (arch == QStringLiteral("arm64")) key = QStringLiteral("windows-arm64");
        else if (arch == QStringLiteral("x86")) key = QStringLiteral("windows-x86");
    }
    if (key.isEmpty() && error) {
        *error = QStringLiteral("官方未提供 %1 / %2 的 Java 运行时").arg(platform, architecture);
    }
    return key;
}

int javaMajorFromVersion(const QString &version)
{
    const auto value = version.trimmed();
    static const QRegularExpression legacy(QStringLiteral("^1\\.(\\d+)"));
    static const QRegularExpression leading(QStringLiteral("^(\\d+)"));
    auto match = legacy.match(value);
    if (match.hasMatch()) return match.captured(1).toInt();
    match = leading.match(value);
    if (match.hasMatch()) return match.captured(1).toInt();
    return 0;
}

QVector<JavaRuntimeEntry> parseJavaRuntimes(const QByteArray &allJson, const QString &platformKey,
                                            QString *error)
{
    QVector<JavaRuntimeEntry> entries;
    const auto document = QJsonDocument::fromJson(allJson);
    if (!document.isObject()) {
        if (error) *error = QStringLiteral("无法解析官方 Java 运行时清单");
        return entries;
    }
    const auto root = document.object();
    if (!root.contains(platformKey)) {
        if (error) *error = QStringLiteral("官方运行时清单没有 %1 平台的条目").arg(platformKey);
        return entries;
    }
    const auto platform = root.value(platformKey).toObject();
    for (auto it = platform.constBegin(); it != platform.constEnd(); ++it) {
        const auto component = it.key();
        for (const auto &value : it.value().toArray()) {
            const auto object = value.toObject();
            const auto manifest = object.value(QStringLiteral("manifest")).toObject();
            JavaRuntimeEntry entry;
            entry.component = component;
            entry.platformKey = platformKey;
            entry.version = object.value(QStringLiteral("version")).toObject()
                                .value(QStringLiteral("name")).toString();
            entry.major = javaMajorFromVersion(entry.version);
            entry.manifestUrl = QUrl(manifest.value(QStringLiteral("url")).toString());
            entry.manifestSize = manifest.value(QStringLiteral("size")).toInteger(-1);
            entry.manifestSha1 = manifest.value(QStringLiteral("sha1")).toString();
            int progress = 100;
            if (object.contains(QStringLiteral("availability")))
                progress = object.value(QStringLiteral("availability")).toObject()
                               .value(QStringLiteral("progress")).toInt(100);
            entry.available = progress >= 100;
            if (entry.isValid()) entries.append(entry);
        }
    }
    if (entries.isEmpty() && error)
        *error = QStringLiteral("官方运行时清单在 %1 平台没有可用条目").arg(platformKey);
    return entries;
}

bool chooseJavaRuntime(const QVector<JavaRuntimeEntry> &entries, const QString &component,
                       int major, JavaRuntimeEntry *chosen, QString *error)
{
    if (chosen) *chosen = {};
    // 声明的组件优先，但必须与游戏声明的主版本一致。
    if (!component.isEmpty()) {
        for (const auto &entry : entries) {
            if (!entry.available || entry.component != component) continue;
            if (major > 0 && entry.major != major) continue;
            if (chosen) *chosen = entry;
            return true;
        }
    }
    for (const auto &entry : entries) {
        if (!entry.available) continue;
        if (major > 0 && entry.major != major) continue;
        if (chosen) *chosen = entry;
        return true;
    }
    if (error) {
        const auto platform = entries.isEmpty() ? QString() : entries.first().platformKey;
        *error = QStringLiteral("没有可用于 Java %1%2 的官方运行时")
                     .arg(major)
                     .arg(platform.isEmpty() ? QString()
                                             : QStringLiteral("（%1）").arg(platform));
    }
    return false;
}

JavaRuntime inspectJava(const QString &path, QString *error)
{
    JavaRuntime runtime;
    QFileInfo target(path);
    QString executable;
    if (target.isDir()) {
        executable = javaExecutableIn(QDir(target.absoluteFilePath()).filePath(QStringLiteral("bin")));
    } else if (target.isFile()
               && (target.fileName() == QStringLiteral("java")
                   || target.fileName() == QStringLiteral("java.exe")
                   || target.fileName() == QStringLiteral("javaw.exe"))) {
        executable = target.absoluteFilePath();
    }
    if (executable.isEmpty()) {
        if (error) *error = QStringLiteral("找不到 Java 可执行文件：%1").arg(path);
        return runtime;
    }
    // 系统 Java 常以符号链接出现（例如 /usr/bin/java -> JDK/bin/java）：
    // 先解析真实路径，release 文件按真实安装目录读取。
    const auto canonical = QFileInfo(executable).canonicalFilePath();
    const QDir bin = QFileInfo(canonical.isEmpty() ? executable : canonical).absoluteDir();
    const auto directory = QDir::cleanPath(bin.absolutePath() + QStringLiteral("/.."));
    QString version;
    QString architecture;
    if (!readRelease(directory, &version, &architecture)) {
        if (error) *error = QStringLiteral("无法读取 Java 版本信息：%1").arg(directory);
        return runtime;
    }
    runtime.component = markerComponent(directory);
    runtime.version = version;
    runtime.major = javaMajorFromVersion(version);
    runtime.architecture = architecture;
    runtime.architectureSource = architecture.isEmpty() ? QString() : QStringLiteral("release");
    runtime.directory = directory;
    runtime.executable = executable;
    runtime.source = markerComponent(directory).isEmpty() ? QStringLiteral("system")
                                                          : QStringLiteral("managed");
    // Mojang 的官方 Java 17 Linux release 没有 OS_ARCH：用可执行文件头补足架构，
    // 仍识别不出时保持空字符串，界面显示「架构未核验」。
    if (runtime.architecture.isEmpty()) {
        const auto detected = executableArchitecture(executable);
        if (!detected.isEmpty()) {
            runtime.architecture = detected;
            runtime.architectureSource = QStringLiteral("executable");
        }
    }
    if (runtime.major <= 0) {
        if (error) *error = QStringLiteral("无法识别 Java 主版本：%1").arg(version);
        return runtime;
    }
    return runtime;
}

QString executableArchitecture(const QString &executable)
{
    return mcmeta::executableArchitecture(executable);
}

bool javaSatisfies(const JavaRuntime &runtime, int requiredMajor)
{
    if (!runtime.isValid() || requiredMajor <= 0) return false;
    if (requiredMajor == 8) return runtime.major == 8;
    return runtime.major >= requiredMajor;
}

bool readJavaRequirement(const QString &versionDirectory, JavaRequirement *requirement,
                         QString *error)
{
    return readJavaRequirement(versionDirectory, mcmeta::nativeArchitecture(), requirement, error);
}

bool readJavaRequirement(const QString &versionDirectory, const QString &gameArchitecture,
                         JavaRequirement *requirement, QString *error)
{
    if (requirement) *requirement = {};
    const QDir directory(versionDirectory.trimmed());
    if (versionDirectory.trimmed().isEmpty() || !directory.exists()) {
        if (error) *error = QStringLiteral("找不到游戏版本目录 %1").arg(versionDirectory);
        return false;
    }
    QJsonObject description;
    QString readError;
    if (!mcmeta::readObject(directory.filePath(directory.dirName() + QStringLiteral(".json")),
                            &description, &readError)) {
        if (error) *error = readError;
        return false;
    }
    const auto declared = description.value(QStringLiteral("javaVersion")).toObject();
    const auto major = declared.value(QStringLiteral("majorVersion")).toInt();
    if (major < 1) {
        // 旧版格式的 Java 8 兜底依据统一由工单 14 的 legacy::javaFallback 提供：
        // 只有官方清单里那批 2013 年、使用 minecraftArguments 且没有 javaVersion
        // 的版本适用；其他缺少声明的描述仍然不猜测。
        const auto fallback = legacy::javaFallback(description);
        if (fallback.applicable) {
            if (requirement) {
                requirement->major = fallback.major;
                requirement->component = fallback.component;
                requirement->architecture = gameArchitecture;
                requirement->declared = false;
                requirement->basis = fallback.basis;
            }
            return true;
        }
        if (requirement) requirement->declared = false;
        if (error) *error = QStringLiteral("版本描述没有声明 Java 主版本，无法核对指定的运行时");
        return false;
    }
    if (requirement) {
        requirement->major = major;
        requirement->component = declared.value(QStringLiteral("component")).toString();
        // 游戏运行架构由上层决定：默认本机；ARM64 整套转译启动时显式传入 x64（工单 19）。
        requirement->architecture = gameArchitecture;
        requirement->declared = true;
        requirement->basis = QStringLiteral("版本描述 javaVersion");
    }
    return true;
}

JavaVerification verifyJavaRuntime(const QString &path, const JavaRequirement &requirement)
{
    JavaVerification result;
    if (path.trimmed().isEmpty() || !QFileInfo::exists(path)) {
        result.problem = JavaProblem::Missing;
        result.message = QStringLiteral("指定的 Java 运行时不存在：%1").arg(path);
        return result;
    }
    QString error;
    const auto runtime = inspectJava(path, &error);
    result.runtime = runtime;
    if (!runtime.isValid()) {
        result.problem = JavaProblem::Unreadable;
        result.message = error.isEmpty()
            ? QStringLiteral("无法识别指定的 Java 运行时：%1").arg(path)
            : error;
        return result;
    }
    if (requirement.major < 1) {
        result.problem = JavaProblem::Unreadable;
        result.message = QStringLiteral("无法确定游戏需要的 Java 主版本，不能使用指定的运行时");
        return result;
    }
    if (!javaSatisfies(runtime, requirement.major)) {
        result.problem = JavaProblem::VersionMismatch;
        result.message = QStringLiteral("游戏需要 Java %1，指定的运行时是 Java %2（%3）")
                             .arg(requirement.major)
                             .arg(runtime.major)
                             .arg(runtime.version);
        return result;
    }
    // 已知架构时必须与游戏运行架构一致；release 与可执行文件都无法识别时不算
    // 已核验（architectureVerified=false），但不据此阻止——Mojang 官方运行时可能
    // 缺少 OS_ARCH，由界面如实显示「架构未核验」。
    // 只有「运行时架构可识别」且「游戏运行架构已知」才算核对过架构。
    result.architectureVerified = !runtime.architecture.isEmpty()
                                  && !requirement.architecture.isEmpty();
    if (!runtime.architecture.isEmpty() && !requirement.architecture.isEmpty()
        && runtime.architecture != requirement.architecture) {
        result.problem = JavaProblem::ArchitectureMismatch;
        result.message = QStringLiteral("指定的运行时是 %1 架构，本机为 %2；"
                                        "游戏原生库需要与 Java 架构一致")
                             .arg(runtime.architecture, requirement.architecture);
        return result;
    }
    result.ok = true;
    return result;
}

QVector<JavaRuntime> compatibleJavaRuntimes(const QString &javaRoot,
                                            const QStringList &candidates,
                                            const JavaRequirement &requirement)
{
    QVector<JavaRuntime> choices;
    QSet<QString> seen;
    const auto add = [&](const QString &path) {
        if (path.trimmed().isEmpty() || !QFileInfo::exists(path)) return;
        const auto runtime = inspectJava(path);
        if (!runtime.isValid()) return;
        if (!javaSatisfies(runtime, requirement.major)) return;
        // 架构未识别的运行时保留为候选：它是官方运行时可能出现的情况，由调用方
        // 按「架构未核验」展示；已知架构的候选仍按游戏运行架构过滤。
        const auto architecture = runtime.architecture.isEmpty() ? requirement.architecture
                                                                 : runtime.architecture;
        if (!architecture.isEmpty() && !requirement.architecture.isEmpty()
            && architecture != requirement.architecture)
            return;
        const auto key = QFileInfo(runtime.executable).canonicalFilePath();
        if (key.isEmpty() || seen.contains(key)) return;
        seen.insert(key);
        choices.append(runtime);
    };
    for (const auto &candidate : candidates) add(candidate);
    const QDir root(javaRoot);
    if (!javaRoot.isEmpty() && root.exists()) {
        for (const auto &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            add(root.filePath(name));
    }
    return choices;
}

QString describeJavaRuntime(const JavaRuntime &runtime)
{
    if (!runtime.isValid()) return QStringLiteral("无法识别的 Java 运行时");
    auto description = QStringLiteral("Java %1").arg(
        runtime.version.isEmpty() ? QString::number(runtime.major) : runtime.version);
    description += QStringLiteral("（%1").arg(
        runtime.architecture.isEmpty() ? QStringLiteral("架构未核验") : runtime.architecture);
    if (runtime.source == QStringLiteral("managed"))
        description += QStringLiteral("，启动器管理");
    else if (runtime.source == QStringLiteral("system"))
        description += QStringLiteral("，本机 Java");
    description += QLatin1Char(')');
    return description;
}

JavaRuntime findManagedJava(const QString &javaRoot, const QString &component, int major)
{
    JavaRuntime exact;
    JavaRuntime fallback;
    QDir root(javaRoot);
    if (javaRoot.isEmpty() || !root.exists()) return {};
    for (const auto &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        auto runtime = inspectJava(root.filePath(name));
        if (!runtime.isValid()) continue;
        if (major > 0 && runtime.major != major) continue;
        runtime.source = QStringLiteral("managed");
        if (!fallback.isValid()) fallback = runtime;
        if (!component.isEmpty() && runtime.component == component) {
            if (!exact.isValid()) exact = runtime;
        }
    }
    return exact.isValid() ? exact : fallback;
}

QString defaultJavaRoot()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/java");
}

QString defaultGameRoot()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base + QStringLiteral("/game");
}

QFuture<JavaInstallResult> installJavaRuntime(
    const JavaInstallRequest &request,
    const std::function<void(const DownloadProgress &)> &progress)
{
    return QtConcurrent::run([request, progress]() {
        JavaInstallResult result;
        const DownloadCancelPtr cancel = request.downloadOptions.cancel;
        auto cancelledNow = [&cancel]() { return cancel && cancel->isCancelled(); };
        if (cancelledNow()) {
            result.cancelled = true;
            result.error = QStringLiteral("已取消");
            return result;
        }
        if (!request.runtime.isValid()) {
            result.error = QStringLiteral("没有可用的 Java 运行时清单条目");
            return result;
        }
        if (request.javaRoot.isEmpty()) {
            result.error = QStringLiteral("没有指定启动器管理的 Java 目录");
            return result;
        }
        if (!request.fetch) {
            result.error = QStringLiteral("未配置下载实现");
            return result;
        }
        const auto directory = QDir(request.javaRoot)
                                   .filePath(safeName(request.runtime.component) + QLatin1Char('-')
                                             + safeName(request.runtime.platformKey));
        // 复用已准备并通过版本识别的运行时：不重复下载。
        auto existing = inspectJava(directory);
        if (existing.isValid() && existing.major == request.runtime.major) {
            existing.component = request.runtime.component;
            existing.source = QStringLiteral("managed");
            result.runtime = existing;
            result.reused = true;
            result.notes << QStringLiteral("复用已准备的 Java %1（%2）")
                                .arg(existing.version, existing.directory);
            return result;
        }

        QByteArray body = request.manifestBody;
        if (body.isEmpty()) {
            const auto meta = downloadJson(request.runtime.manifestUrl, request.source,
                                           request.fetch,
                                           request.allowMetadataSourceSwitch, cancel);
            if (!meta.ok) {
                if (cancelledNow()) {
                    result.cancelled = true;
                    result.error = QStringLiteral("已取消");
                    return result;
                }
                QString error = meta.error;
                if (!meta.recovery.isEmpty())
                    error += QStringLiteral("；可%1")
                                 .arg(meta.recovery.join(QStringLiteral("、")));
                result.error = QStringLiteral("无法获取 Java 运行时清单：%1").arg(error);
                result.gated = meta.gated;
                result.gateCategory = meta.category;
                result.gateError = meta.error;
                result.gateRecovery = meta.recovery;
                return result;
            }
            body = meta.body;
            if (meta.switched)
                result.notes << QStringLiteral("Java 运行时清单由%1取得（仅为该元数据临时换源）")
                                    .arg(downloadSourceName(meta.source));
        }
        if (!request.runtime.manifestSha1.isEmpty()) {
            const auto actual = QString::fromLatin1(
                QCryptographicHash::hash(body, QCryptographicHash::Sha1).toHex());
            if (actual.compare(request.runtime.manifestSha1, Qt::CaseInsensitive) != 0) {
                result.error = QStringLiteral("Java 运行时清单的 SHA1 校验未通过");
                return result;
            }
        }
        QVector<DownloadItem> items;
        QStringList directories;
        QVector<QPair<QString, QString>> links;
        QSet<QString> executables;
        QString parseError;
        if (!parseManifest(body, &items, &directories, &links, &executables, &parseError)) {
            result.error = parseError;
            return result;
        }
        QDir().mkpath(directory);
        for (const auto &path : directories) {
            if (!QDir().mkpath(QDir(directory).filePath(path))) {
                result.error = QStringLiteral("无法建立运行时目录 %1").arg(path);
                return result;
            }
        }
        DownloadOptions options = request.downloadOptions;
        options.allowSourceSwitch = request.source.allowsSourceSwitch();
        options.cancel = cancel;
        const auto downloads = downloadFiles(items, directory, request.fetch,
                                             request.source.preferred, progress, options);
        result.paused = downloads.paused;
        result.local = downloads.local;
        result.fileOutcomes = downloads.files;
        if (downloads.cancelled || cancelledNow()) {
            result.cancelled = true;
            result.error = QStringLiteral("已取消");
            result.files = items.size();
            result.downloaded = downloads.downloaded;
            result.localReused = downloads.reused;
            result.bytes = downloads.reusedBytes + downloads.downloadedBytes;
            result.downloadedBytes = downloads.downloadedBytes;
            return result;
        }
        if (!downloads.ok()) {
            if (downloads.paused > 0) {
                QStringList paused;
                for (const auto &file : downloads.files) {
                    if (file.paused) paused << file.label;
                }
                result.error = QStringLiteral(
                    "Java 运行时文件因锁定来源缺项暂停（%1）：%2。已通过校验的文件保留；"
                    "可重试，或改选其他来源后重新准备运行时。游戏文件与其他安装不受影响。")
                                   .arg(paused.join(QStringLiteral("，")),
                                        downloads.pauseSummary());
            } else {
                result.error = QStringLiteral("Java 运行时下载失败：%1")
                                   .arg(downloads.failures.join(QStringLiteral("；")));
            }
            return result;
        }
        result.files = items.size();
        result.downloaded = downloads.downloaded;
        result.localReused = downloads.reused;
        result.bytes = downloads.reusedBytes + downloads.downloadedBytes;
        result.downloadedBytes = downloads.downloadedBytes;
        for (const auto &item : items) {
            if (!executables.contains(item.relativePath)) continue;
            const auto path = QDir(directory).filePath(item.relativePath);
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                          | QFileDevice::ExeOwner | QFileDevice::ReadGroup
                                          | QFileDevice::ExeGroup | QFileDevice::ReadOther
                                          | QFileDevice::ExeOther);
        }
        for (const auto &link : links) {
            const auto &path = link.first;
            const auto &target = link.second;
            const auto linkPath = QDir(directory).filePath(path);
            const auto resolved = QDir::cleanPath(
                QFileInfo(linkPath).absolutePath() + QLatin1Char('/') + target);
            const auto root = QDir(directory).absolutePath() + QLatin1Char('/');
            // 目标由清单给出：只接受仍位于运行时目录内的相对链接。
            if (!resolved.startsWith(root)) {
                result.error = QStringLiteral("运行时链接目标越界：%1").arg(path);
                return result;
            }
            QDir().mkpath(QFileInfo(linkPath).absolutePath());
            QFile::remove(linkPath);
            std::error_code code;
            std::filesystem::create_symlink(target.toStdString(), linkPath.toStdString(), code);
            if (code && !QFile::copy(resolved, linkPath)) {
                result.error = QStringLiteral("无法建立运行时链接 %1").arg(path);
                return result;
            }
        }
        // 记录组件与版本：之后复用运行时和界面展示都不必反推目录名。
        QJsonObject marker;
        marker.insert(QStringLiteral("component"), request.runtime.component);
        marker.insert(QStringLiteral("platformKey"), request.runtime.platformKey);
        marker.insert(QStringLiteral("version"), request.runtime.version);
        marker.insert(QStringLiteral("major"), request.runtime.major);
        marker.insert(QStringLiteral("installedAt"),
                      QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        QSaveFile file(QDir(directory).filePath(markerName));
        if (file.open(QIODevice::WriteOnly)) {
            file.write(QJsonDocument(marker).toJson(QJsonDocument::Indented));
            file.commit();
        }
        auto runtime = inspectJava(directory);
        if (!runtime.isValid()) {
            result.error = QStringLiteral("运行时缺少 release 信息或 bin/java：%1").arg(directory);
            return result;
        }
        if (runtime.major != request.runtime.major) {
            result.error = QStringLiteral("准备好的 Java 主版本为 %1，与清单声明的 %2 不同")
                               .arg(runtime.major)
                               .arg(request.runtime.major);
            return result;
        }
        runtime.component = request.runtime.component;
        runtime.source = QStringLiteral("managed");
        result.runtime = runtime;
        result.notes << QStringLiteral("已下载 Java %1（%2）").arg(runtime.version, directory);
        return result;
    });
}
