#include "install.h"

#include "gameruntime.h"
#include "legacy.h"
#include "downloadsupport.h"
#include "optifineinstall.h"
#include "optifinemeta.h"
#include "versionmeta.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QtConcurrentRun>

namespace {

constexpr qint64 kMaxBodyBytes = 64LL * 1024 * 1024;
const QString assetBaseUrl = QStringLiteral("https://resources.download.minecraft.net");

QByteArray hashOf(const QByteArray &body)
{
    return QCryptographicHash::hash(body, QCryptographicHash::Sha1).toHex();
}

bool bodyMatches(const QByteArray &body, const QString &sha1, qint64 size)
{
    if (size >= 0 && body.size() != size) return false;
    if (sha1.isEmpty()) return true;
    return hashOf(body).compare(sha1.toLatin1(), Qt::CaseInsensitive) == 0;
}

bool readFile(const QString &path, QByteArray *body)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > kMaxBodyBytes) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    *body = file.readAll();
    return true;
}

bool writeFile(const QString &path, const QByteArray &body, QString *error)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        *error = QStringLiteral("无法建立目录 %1").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size()
        || !file.commit()) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        return false;
    }
    return true;
}

QString versionClientPath(const QString &id)
{
    return QStringLiteral("versions/") + id + QLatin1Char('/') + id + QStringLiteral(".jar");
}

// 按来源策略取元数据 JSON：自动模式在首选来源失败时改用另一来源；
// 锁定模式只向锁定来源请求，失败时经 gate 带回恢复动作，不向其他来源发请求。
// 瞬时错误（429/5xx/超时/网络）在同一来源上额外重试一次；404 等缺项不重试，
// 因此来源顺序、锁定 gating 与恢复动作都保持原语义。
bool fetchJson(const QUrl &official, const QString &category,
               const DownloadSourcePolicy &policy, const CatalogFetch &fetch,
               bool allowMetadataSourceSwitch, QByteArray *body,
               DownloadSource *actualSource, InstallGate *gate, QString *error)
{
    MetadataPrefetchItem request;
    request.official = official;
    request.category = category;
    request.maxBytes = kMaxBodyBytes;
    request.allowOtherSource = allowMetadataSourceSwitch;
    MetadataPrefetchOptions options;
    options.concurrency = 1;
    options.retries = 1;
    options.retryDelayMs = 200;
    options.rateLimitDelayMs = 600;
    const auto meta = downloadMetadataBatch({request}, policy, fetch, options).items.first();
    if (!meta.ok) {
        if (gate) {
            gate->active = meta.gated;
            gate->category = meta.category;
            gate->locked = meta.preferred;
            gate->alternative = meta.preferred == DownloadSource::Official
                ? DownloadSource::BmclApi
                : DownloadSource::Official;
            gate->attemptedUrl = meta.attemptedUrl;
            gate->error = meta.error;
            gate->recovery = meta.recovery;
        }
        *error = meta.error;
        return false;
    }
    *body = meta.body;
    if (actualSource) *actualSource = meta.source;
    if (gate) {
        gate->active = false;
        gate->category.clear();
        gate->error.clear();
        gate->recovery.clear();
    }
    return true;
}

QString metadataSwitchNote(const DownloadSourcePolicy &policy, DownloadSource actual,
                           const QString &category)
{
    if (actual == policy.preferred) return {};
    if (policy.locked())
        return QStringLiteral("%1由%2取得（仅为该元数据临时改用另一来源，文件下载仍遵守%3锁定）")
            .arg(category, downloadSourceName(actual), downloadSourceName(policy.preferred));
    return QStringLiteral("%1改从%2取得（%3未能取得该文件）")
        .arg(category, downloadSourceName(actual), downloadSourceName(policy.preferred));
}

// 把元数据取数的锁定 gating 结果映射成安装暂停信息（供并行预取与单项取数共用）。
InstallGate gateFromMetadata(const DownloadMetadata &meta)
{
    InstallGate gate;
    gate.active = meta.gated;
    gate.category = meta.category;
    gate.locked = meta.preferred;
    gate.alternative = meta.preferred == DownloadSource::Official ? DownloadSource::BmclApi
                                                                    : DownloadSource::Official;
    gate.attemptedUrl = meta.attemptedUrl;
    gate.error = meta.error;
    gate.recovery = meta.recovery;
    return gate;
}

// Java 运行时准备的结果：可在游戏文件下载期间由后台线程执行，下载完成后合并回
// InstallResult，避免 Java 与游戏文件串行等待。
struct JavaPrepOutcome {
    QString error;  // 非空表示 Java 未就绪；空表示已就绪或无需准备
    bool cancelled = false;
    bool gated = false;
    InstallGate gate;
    JavaRuntime runtime;
    bool reused = false;
    bool downloaded = false;
    QStringList notes;
    int local = 0;
    int paused = 0;
    QStringList pausedFiles;
    QVector<DownloadFileOutcome> fileOutcomes;
};

QString loggingPath(const QJsonObject &logging, QString *id)
{
    const auto file = logging.value(QStringLiteral("client")).toObject()
                          .value(QStringLiteral("file")).toObject();
    *id = file.value(QStringLiteral("id")).toString();
    if (id->isEmpty() || !mcmeta::safeRelative(*id) || id->contains(QLatin1Char('/')))
        return {};
    return QStringLiteral("assets/log_configs/") + *id;
}

struct CategoryBuilder {
    QVector<InstallCategory> categories;
    void add(const DownloadItem &item, bool reusable)
    {
        int index = -1;
        for (int current = 0; current < categories.size(); ++current) {
            if (categories.at(current).name == item.category) {
                index = current;
                break;
            }
        }
        if (index < 0) {
            categories.append(InstallCategory{item.category});
            index = categories.size() - 1;
        }
        auto &category = categories[index];
        ++category.count;
        if (item.size >= 0) category.bytes += item.size;
        if (reusable) {
            ++category.reusable;
            if (item.size >= 0) category.reusableBytes += item.size;
        }
    }
};

// 把已存在且校验通过的文件从复用目录链接或复制到目标位置；两份内容都不改动。
// 先写到目标目录内的临时名字，最后一步用 activateStagedFile 原子替换：
// 链接或复制失败、改名失败都不会删掉已经存在的目标文件。
bool reuseExistingFile(const QString &source, const QString &target, QString *error)
{
    QDir().mkpath(QFileInfo(target).absolutePath());
    // 相对路径的复用来源若原样写进符号链接，会相对目标所在目录解析而失效；
    // 链接目标必须是绝对路径，复制回落不受影响。
    const auto absoluteSource = QFileInfo(source).absoluteFilePath();
    // 先链接/复制到目标目录内的临时名字，再原子替换目标：失败时已有目标文件保持不变。
    const auto incoming = target + QStringLiteral(".reuse");
    QFile::remove(incoming);
    if (!QFile::link(absoluteSource, incoming) && !QFile::copy(absoluteSource, incoming)) {
        *error = QStringLiteral("无法复用现有文件 %1").arg(source);
        return false;
    }
    if (!activateStagedFile(incoming, target, error)) {
        QFile::remove(incoming);
        return false;
    }
    return true;
}

bool compatibleJava(const JavaRuntime &runtime, int required, const QString &gameArchitecture,
                    bool translated)
{
    if (!javaSatisfies(runtime, required)) return false;
    if (runtime.architecture.isEmpty()) {
        // 原生路径允许未声明架构（例如 Mojang 的 Java 17 Linux 运行时）；
        // 转译路径必须已核验为 x86_64，不能拿未知架构冒充整套转译。
        return !translated;
    }
    return runtime.architecture == gameArchitecture;
}

} // namespace

const InstallCategory *InstallPlan::category(const QString &name) const
{
    for (const auto &entry : categories) {
        if (entry.name == name) return &entry;
    }
    return nullptr;
}

QString InstallResult::recoverySummary() const
{
    if (recovered <= 0) return {};
    return QStringLiteral("已恢复 %1 个上次中断的下载").arg(recovered);
}

void InstallProgressState::update(const DownloadProgress &progress)
{
    QMutexLocker lock(&mutex);
    data = progress;
}

void InstallProgressState::setPhase(const QString &phase)
{
    QMutexLocker lock(&mutex);
    phaseText = phase;
}

DownloadProgress InstallProgressState::progress() const
{
    QMutexLocker lock(&mutex);
    return data;
}

QString InstallProgressState::phase() const
{
    QMutexLocker lock(&mutex);
    return phaseText;
}

bool buildInstallPlan(const CatalogVersion &version, const CatalogFetch &fetch,
                      const CatalogCache &cache, const DownloadSourcePolicy &source,
                      const QString &gameRoot, const QString &reuseRoot, InstallPlan *plan,
                      QString *error, const RuntimeEnvironment &environment,
                      bool allowMetadataSourceSwitch, const InstallMetadataPrefetch *prefetch)
{
    auto fail = [plan, error](const QString &message) {
        plan->loaded = false;
        plan->error = message;
        if (error) *error = message;
        return false;
    };
    *plan = InstallPlan{};
    plan->versionId = version.id;
    plan->versionType = version.type;
    if (version.id.isEmpty() || !mcmeta::safeRelative(version.id)) {
        return fail(QStringLiteral("版本标识不能安全地用作文件路径：%1").arg(version.id));
    }
    if (gameRoot.isEmpty()) return fail(QStringLiteral("没有指定启动器管理的游戏目录"));

    // 版本描述：优先使用缓存，缓存内容必须与清单声明的 SHA1 一致。
    QByteArray body;
    const auto cacheFile = cache.versionFile(version);
    const bool cached = readFile(cacheFile, &body) && bodyMatches(body, version.sha1, -1);
    if (!cached) {
        DownloadSource versionSource = source.preferred;
        if (prefetch && prefetch->hasVersion) {
            // 使用与 Java 运行时清单并行预取的版本描述，不再重复请求。
            const auto &meta = prefetch->version;
            if (!meta.ok) {
                plan->gate = gateFromMetadata(meta);
                return fail(QStringLiteral("无法获取版本 %1 的描述：%2")
                                .arg(version.id, meta.error));
            }
            body = meta.body;
            versionSource = meta.source;
        } else {
            QString fetchError;
            if (!fetchJson(version.url, QStringLiteral("版本描述"), source, fetch,
                           allowMetadataSourceSwitch, &body, &versionSource, &plan->gate,
                           &fetchError))
                return fail(QStringLiteral("无法获取版本 %1 的描述：%2").arg(version.id, fetchError));
        }
        if (!bodyMatches(body, version.sha1, -1))
            return fail(QStringLiteral("版本 %1 的描述 SHA1 校验未通过").arg(version.id));
        const auto note = metadataSwitchNote(source, versionSource, QStringLiteral("版本描述"));
        if (!note.isEmpty()) plan->notes << note;
        // 把取到的版本描述写入缓存：再次安装与浏览预览都直接复用，断网时也可用。
        if (!cache.directory.isEmpty()) {
            QString cacheError;
            writeFile(cacheFile, body, &cacheError);
        }
    }
    const auto document = QJsonDocument::fromJson(body);
    if (!document.isObject()) return fail(QStringLiteral("版本描述不是有效的 JSON 对象"));
    const auto data = document.object();
    plan->versionBody = body;
    plan->versionDirectory = QDir(gameRoot).filePath(QStringLiteral("versions/") + version.id);

    // 先确定游戏运行架构：安装清单里的 Java 与原生库都要符合同一个架构。
    const auto runtimePlan = planGameRuntime(data, environment);
    plan->gameArchitecture = runtimePlan.gameArchitecture;
    plan->translated = runtimePlan.translated;
    plan->runtimeChoice = gameRuntimeChoiceName(runtimePlan.choice);
    plan->runtimeNotes = runtimePlan.notes;
    plan->notes << runtimePlan.notes;
    if (!runtimePlan.usable()) {
        return fail(QStringLiteral("没有可用的游戏运行架构：%1")
                        .arg(runtimePlan.missing.join(QStringLiteral("；"))));
    }
    plan->notes << runtimePlan.libraries.problems;

    const auto java = data.value(QStringLiteral("javaVersion")).toObject();
    plan->javaMajor = java.value(QStringLiteral("majorVersion")).toInt();
    plan->javaComponent = java.value(QStringLiteral("component")).toString();
    bool javaFallback = false;
    if (plan->javaMajor <= 0) {
        // 2013 年的 18 个旧格式版本没有 javaVersion 声明：按官方启动器的默认
        // Java 8（jre-legacy）准备，并在说明里标明这是兼容兜底而非声明的硬性要求。
        const auto fallback = legacy::javaFallback(data);
        if (fallback.applicable) {
            plan->javaMajor = fallback.major;
            plan->javaComponent = fallback.component;
            javaFallback = true;
            plan->notes << fallback.basis;
        } else {
            plan->notes << QStringLiteral("版本描述未声明 Java 要求，需要手动指定运行时");
        }
    }
    if (!plan->javaComponent.isEmpty())
        plan->notes << (javaFallback
                            ? QStringLiteral("按兜底依据准备 Java %1（%2），未在版本描述中声明")
                                  .arg(plan->javaMajor)
                                  .arg(plan->javaComponent)
                            : QStringLiteral("版本声明使用 Java %1（%2）")
                                  .arg(plan->javaMajor)
                                  .arg(plan->javaComponent));

    QSet<QString> seen;
    CategoryBuilder builder;
    auto appendItem = [&](DownloadItem item, bool *reusable) {
        if (item.relativePath.isEmpty() || !mcmeta::safeRelative(item.relativePath)
            || seen.contains(item.relativePath))
            return;
        seen.insert(item.relativePath);
        const auto target = QDir(gameRoot).filePath(item.relativePath);
        bool available = fileMatches(target, item.sha1, item.size);
        if (!available && !reuseRoot.isEmpty()) {
            available = fileMatches(QDir(reuseRoot).filePath(item.relativePath), item.sha1,
                                    item.size);
        }
        *reusable = available;
        builder.add(item, available);
        if (item.size < 0) ++plan->unknownSizes;
        else plan->totalBytes += item.size;
        if (available) {
            ++plan->reusableFiles;
            if (item.size > 0) plan->reusableBytes += item.size;
        }
        plan->files.append(item);
    };

    // 版本描述本身：安装后启动流程直接从 versions/<id>/<id>.json 读取。
    {
        DownloadItem item;
        item.relativePath = QStringLiteral("versions/") + version.id + QLatin1Char('/')
            + version.id + QStringLiteral(".json");
        item.url = version.url;
        item.sha1 = version.sha1;
        item.size = body.size();
        item.category = QStringLiteral("版本描述");
        item.label = version.id + QStringLiteral(".json");
        bool reusable = false;
        appendItem(item, &reusable);
    }

    const auto client = data.value(QStringLiteral("downloads")).toObject()
                            .value(QStringLiteral("client")).toObject();
    if (client.isEmpty()) {
        plan->notes << QStringLiteral("版本描述未声明客户端文件");
        return fail(QStringLiteral("版本描述未声明客户端文件，无法安装"));
    }
    {
        DownloadItem item;
        item.relativePath = versionClientPath(version.id);
        item.url = QUrl(client.value(QStringLiteral("url")).toString());
        item.sha1 = client.value(QStringLiteral("sha1")).toString();
        item.size = client.value(QStringLiteral("size")).toInteger(-1);
        item.category = QStringLiteral("客户端");
        item.label = version.id + QStringLiteral(".jar");
        if (item.url.isEmpty()) return fail(QStringLiteral("客户端文件没有下载地址"));
        plan->clientPath = item.relativePath;
        bool reusable = false;
        appendItem(item, &reusable);
    }

    // 依赖库与原生库按游戏运行架构选择：classpath 与原生库都必须属于同一架构，
    // 官方缺包时只使用已核实的兼容库，不按本机架构猜分类器。
    const auto selection = selectLibraries(data, mcmeta::platformName(),
                                           runtimePlan.gameArchitecture, environment.fallbacks);
    for (const auto &problem : selection.problems) plan->notes << problem;
    for (const auto &entry : selection.libraries) {
        if (!mcmeta::safeRelative(entry.path)) {
            plan->notes << QStringLiteral("依赖库 %1 的文件路径无效").arg(entry.path);
            continue;
        }
        // 旧格式的 natives 映射与 classifiers 由 selectLibraries 统一选入；
        // ${arch} 也在同一个游戏运行架构下展开，安装与启动不会各选一套。
        DownloadItem item;
        item.relativePath = QStringLiteral("libraries/") + entry.path;
        item.url = entry.url;
        item.sha1 = entry.sha1;
        item.size = entry.size;
        item.category = QStringLiteral("依赖库");
        item.label = entry.name.isEmpty() ? entry.path : entry.name;
        if (item.url.isEmpty()) {
            plan->notes << QStringLiteral("依赖库 %1 没有下载地址").arg(item.label);
            continue;
        }
        bool reusable = false;
        appendItem(item, &reusable);
    }

    // 资源索引：需要先取得索引内容才能列出资源对象。目标目录或复用目录里已有
    // 且校验通过的索引直接读取，避免重复下载。
    const auto assetIndex = data.value(QStringLiteral("assetIndex")).toObject();
    if (assetIndex.isEmpty()) return fail(QStringLiteral("版本描述未声明资源索引"));
    plan->assetIndexId = assetIndex.value(QStringLiteral("id")).toString();
    const auto indexSha1 = assetIndex.value(QStringLiteral("sha1")).toString();
    const auto indexSize = assetIndex.value(QStringLiteral("size")).toInteger(-1);
    if (plan->assetIndexId.isEmpty() || !mcmeta::safeRelative(plan->assetIndexId)
        || plan->assetIndexId.contains(QLatin1Char('/')))
        return fail(QStringLiteral("资源索引标识无效：%1").arg(plan->assetIndexId));
    const auto indexPath = QStringLiteral("assets/indexes/") + plan->assetIndexId
        + QStringLiteral(".json");
    QByteArray indexBody;
    bool indexRead = readFile(QDir(gameRoot).filePath(indexPath), &indexBody)
            && bodyMatches(indexBody, indexSha1, indexSize);
    if (!indexRead && !reuseRoot.isEmpty()) {
        indexRead = readFile(QDir(reuseRoot).filePath(indexPath), &indexBody)
            && bodyMatches(indexBody, indexSha1, indexSize);
    }
    if (!indexRead) {
        QString fetchError;
        DownloadSource indexSource = source.preferred;
        if (!fetchJson(QUrl(assetIndex.value(QStringLiteral("url")).toString()),
                       QStringLiteral("资源索引"), source, fetch, allowMetadataSourceSwitch,
                       &indexBody, &indexSource, &plan->gate, &fetchError))
            return fail(QStringLiteral("无法获取资源索引 %1：%2").arg(plan->assetIndexId, fetchError));
        const auto note = metadataSwitchNote(source, indexSource, QStringLiteral("资源索引"));
        if (!note.isEmpty()) plan->notes << note;
    }
    if (!bodyMatches(indexBody, indexSha1, indexSize))
        return fail(QStringLiteral("资源索引 %1 的 SHA1 校验未通过").arg(plan->assetIndexId));
    plan->indexBody = indexBody;
    {
        DownloadItem item;
        item.relativePath = indexPath;
        item.url = QUrl(assetIndex.value(QStringLiteral("url")).toString());
        item.sha1 = indexSha1;
        item.size = indexSize >= 0 ? indexSize : indexBody.size();
        item.category = QStringLiteral("资源索引");
        item.label = plan->assetIndexId + QStringLiteral(".json");
        bool reusable = false;
        appendItem(item, &reusable);
    }

    const auto indexDocument = QJsonDocument::fromJson(indexBody);
    const auto objects = indexDocument.object().value(QStringLiteral("objects")).toObject();
    if (!indexDocument.isObject() || objects.isEmpty())
        return fail(QStringLiteral("资源索引 %1 没有可安装的资源对象").arg(plan->assetIndexId));
    static const QRegularExpression validHash(QStringLiteral("^[a-f0-9]{40}$"));
    for (auto it = objects.constBegin(); it != objects.constEnd(); ++it) {
        const auto object = it.value().toObject();
        const auto hash = object.value(QStringLiteral("hash")).toString();
        if (!validHash.match(hash).hasMatch()) {
            plan->notes << QStringLiteral("资源 %1 的校验值无效，已跳过").arg(it.key());
            continue;
        }
        DownloadItem item;
        item.relativePath = QStringLiteral("assets/objects/") + hash.left(2) + QLatin1Char('/')
            + hash;
        item.url = QUrl(assetBaseUrl + QLatin1Char('/') + hash.left(2) + QLatin1Char('/') + hash);
        item.sha1 = hash;
        item.size = object.value(QStringLiteral("size")).toInteger(-1);
        item.category = QStringLiteral("资源对象");
        item.label = it.key();
        bool reusable = false;
        appendItem(item, &reusable);
    }

    // 日志配置：现代版本启动时作为 JVM 参数引用。
    QString loggingId;
    const auto logging = loggingPath(data.value(QStringLiteral("logging")).toObject(), &loggingId);
    if (!logging.isEmpty()) {
        if (!sourceProvidesCategory(source.preferred, QStringLiteral("日志配置"))) {
            if (source.locked())
                plan->notes << QStringLiteral(
                    "日志配置未由 BMCLAPI 镜像：锁定 BMCLAPI 时该文件会暂停，等待你选择重试、"
                    "提供经校验的本地补件或仅为该文件临时改用官方源");
            else
                plan->notes << QStringLiteral(
                    "日志配置仅官方源提供（BMCLAPI 未镜像该文件），将直接从官方源取得");
        }
        const auto file = data.value(QStringLiteral("logging")).toObject()
                              .value(QStringLiteral("client")).toObject()
                              .value(QStringLiteral("file")).toObject();
        DownloadItem item;
        item.relativePath = logging;
        item.url = QUrl(file.value(QStringLiteral("url")).toString());
        item.sha1 = file.value(QStringLiteral("sha1")).toString();
        item.size = file.value(QStringLiteral("size")).toInteger(-1);
        item.category = QStringLiteral("日志配置");
        item.label = loggingId;
        if (item.url.isEmpty())
            plan->notes << QStringLiteral("日志配置没有下载地址");
        else {
            bool reusable = false;
            appendItem(item, &reusable);
        }
    }

    plan->categories = builder.categories;
    if (plan->files.size() > 1 && !source.locked())
        plan->notes << QStringLiteral(
            "自动换源：某个文件超时、缺失或校验失败时，只为该文件改用另一来源，其他下载继续");
    if (source.locked())
        plan->notes << QStringLiteral("锁定来源：%1。缺失文件会暂停并等待你的选择；"
                                      "其他独立文件继续下载，临时授权只影响选定文件。")
                           .arg(source.name());
    if (plan->unknownSizes > 0)
        plan->notes << QStringLiteral("有 %1 个文件未声明大小，预计下载量未包含它们")
                           .arg(plan->unknownSizes);
    plan->loaded = true;
    return true;
}

namespace {

OptiFineAutoSource optiFineAutoSourceFor(const OptiFineSelection &selection)
{
    OptiFineAutoSource source;
    source.url = selection.autoSourceUrl;
    source.sha1 = selection.autoSourceSha1;
    source.size = selection.autoSourceSize;
    source.publisher = selection.autoSourcePublisher;
    return source;
}

QString optiFineBlockMessage(const OptiFineCompatibility &compat)
{
    auto message = compat.summary.isEmpty() ? optiFineCompatibilityLabel(compat.status)
                                            : compat.summary;
    if (!compat.reason.isEmpty()) message += QStringLiteral("：") + compat.reason;
    if (!compat.alternatives.isEmpty())
        message += QStringLiteral(" 可选替代：") + compat.alternatives.join(QStringLiteral("；"));
    return message;
}

QString optiFineGuidance(const OptiFineBuild &build)
{
    return QStringLiteral(
        "尚未取得 OptiFine 安装包：请前往 OptiFine 官方下载页 %1 下载与 Minecraft %2 匹配的 %3，"
        "然后选择本地安装包继续；已选的游戏、加载器与 OptiFine 版本会保留。")
        .arg(optiFineDownloadsUrl().toString(), build.gameVersion, build.fileName);
}

// Before anything is written: check the publisher-grounded compatibility of the
// OptiFine selection, the already-chosen local package (or a verified managed
// cache copy), and the Forge mod entry required for combined installation.
// Read-only; never downloads, runs an installer or touches the game directory.
bool checkOptiFineBeforeWrites(const InstallRequest &request, const OptiFineBuild &build,
                               const QString &resolvedLoaderBuild,
                               const OptiFineAutoSource &autoSource, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    const auto loaderKey = request.loader.valid() ? loaderKindKey(request.loader.kind) : QString();
    const auto compat = evaluateOptiFineCombination(request.version.id, loaderKey,
                                                    resolvedLoaderBuild, build, nullptr);
    if (!compat.installable()) return fail(optiFineBlockMessage(compat));
    // Forge 与 NeoForge 1.20.1 都从实例 mods/ 加载 Forge 兼容模组；组合安装要求
    // OptiFine 安装包带 Forge 模组入口（mods.toml / ITransformationService / tweaker）。
    const bool forgeMod = request.loader.valid()
        && (request.loader.kind == LoaderKind::Forge
            || request.loader.kind == LoaderKind::NeoForge);
    const auto gameRoot = QFileInfo(request.gameRoot).absoluteFilePath();
    const auto cachePath = QDir(gameRoot).filePath(QStringLiteral(".launcher/cache/optifine/")
                                                   + build.fileName);
    const auto localPath = request.optifine.packagePath.trimmed();
    if (!localPath.isEmpty()) {
        OptiFinePackage package;
        QString inspectError;
        if (!inspectOptiFinePackage(localPath, &package, &inspectError))
            return fail(QStringLiteral("无法使用所选安装包：%1").arg(inspectError));
        QString matchError;
        if (!optiFinePackageMatches(package, build, &matchError)) return fail(matchError);
        if (forgeMod && !package.forgeMod)
            return fail(QStringLiteral(
                "所选 OptiFine 安装包没有 Forge 兼容模组入口（META-INF/mods.toml、"
                "ITransformationService 与 OptiFineForgeTweaker），不能作为 Forge/NeoForge "
                "兼容模组加载；请使用官方安装包或改选独立安装"));
        if (error) error->clear();
        return true;
    }
    if (!autoSource.isEmpty()) {
        QString sourceError;
        if (!validateOptiFineAutoSource(autoSource, build, &sourceError)) return fail(sourceError);
        if (error) error->clear();
        return true;
    }
    if (QFileInfo(cachePath).isFile()) {
        OptiFinePackage package;
        QString inspectError;
        if (inspectOptiFinePackage(cachePath, &package, &inspectError)) {
            QString matchError;
            if (optiFinePackageMatches(package, build, &matchError)
                && (!forgeMod || package.forgeMod)) {
                if (error) error->clear();
                return true;
            }
        }
    }
    return fail(optiFineGuidance(build));
}

} // namespace

QFuture<InstallResult> installVersion(const InstallRequest &request,
                                      std::shared_ptr<InstallProgressState> progress)
{
    return QtConcurrent::run([request, progress]() {
        InstallResult result;
        result.versionId = request.version.id;
        result.sourceKey = downloadSourceKey(request.source.preferred);
        result.sourceName = downloadSourceName(request.source.preferred);
        result.sourceModeKey = request.source.key();
        result.sourceModeName = request.source.name();
        // 所有路径（原版、加载器成功/失败、Java 补件）都从这里刷新同一份来源摘要：
        // 本地补件、暂停与换源数量必须同时出现在计数与摘要里，不能只报基础下载。
        auto refreshSourceSummary = [&result]() {
            result.sourceSummary = downloadSourceSummary(
                result.reused, result.downloadedOfficial, result.downloadedBmclapi,
                result.switched, result.local, result.paused);
        };
        auto setPhase = [&progress](const QString &phase) {
            if (progress) progress->setPhase(phase);
        };
        auto fail = [&result](const QString &message, bool addRecovery = true) {
            result.ok = false;
            result.error = message;
            // 安装只写启动器管理的游戏目录，从不改动实例目录；失败时把可执行的操作
            // 一并交给界面，玩家不必猜下一步做什么。
            if (addRecovery) {
                result.recoveryActions
                    << QStringLiteral("原有游戏实例与存档没有改动，仍可继续启动")
                    << QStringLiteral("修正原因后重试安装：已通过校验的文件会直接复用，"
                                      "不会重新下载");
            }
            return result;
        };
        const DownloadCancelPtr cancel = request.cancel;
        auto cancelledNow = [&cancel]() { return cancel && cancel->isCancelled(); };
        // 本线程的元数据取数（版本描述/资源索引/加载器元数据/Java 清单）共用取消令牌，
        // 取消时 httpFetch 会 abort 在途 QNetworkReply，不再拖到超时。
        MetadataCancelScope cancelScope(cancel);
        auto returnCancelled = [&]() {
            result.ok = false;
            result.cancelled = true;
            result.error = QStringLiteral("已取消");
            result.failures.clear();
            result.recoveryActions.clear();
            refreshSourceSummary();
            setPhase(QStringLiteral("已取消，已保留可续传的断点"));
            if (progress) {
                DownloadProgress snapshot = progress->progress();
                snapshot.cancelled = true;
                snapshot.finished = true;
                progress->update(snapshot);
            }
            return result;
        };
        if (!request.fetch) return fail(QStringLiteral("未配置取数实现"));
        if (!request.download) return fail(QStringLiteral("未配置下载实现"));
        if (request.gameRoot.isEmpty()) return fail(QStringLiteral("没有指定启动器管理的游戏目录"));

        OptiFineBuild optiFineRelease;
        if (request.optifine.enabled) {
            if (request.optifine.build.trimmed().isEmpty())
                return fail(QStringLiteral("已选择 OptiFine，但没有指定 OptiFine 发行版"), false);
            optiFineRelease = optiFineBuild(request.version.id, request.optifine.build.trimmed());
            if (!optiFineRelease.isValid())
                return fail(QStringLiteral("OptiFine 构建标识无效：%1").arg(request.optifine.build),
                            false);
        }

        setPhase(QStringLiteral("正在读取版本描述与资源索引…"));
        // 元数据并行：版本描述（缓存缺失时）与 Java 运行时清单互不依赖，用同一批次并行
        // 预取；版本描述命中缓存时仍预取 Java 清单，供稍后与文件下载重叠准备运行时。
        const bool prefetchJava = request.installJava && request.allowJavaDownload;
        const auto versionCacheFile = request.cache.versionFile(request.version);
        QByteArray cachedVersionBody;
        const bool versionCached = readFile(versionCacheFile, &cachedVersionBody)
            && bodyMatches(cachedVersionBody, request.version.sha1, -1);
        const bool prefetchVersion = !versionCached;
        InstallMetadataPrefetch metadataPrefetch;
        bool hasJavaManifest = false;
        DownloadMetadata javaManifestMeta;
        if (prefetchVersion || prefetchJava) {
            QVector<MetadataPrefetchItem> items;
            if (prefetchVersion) {
                MetadataPrefetchItem item;
                item.official = request.version.url;
                item.category = QStringLiteral("版本描述");
                item.maxBytes = kMaxBodyBytes;
                item.allowOtherSource = request.allowMetadataSourceSwitch;
                items.append(item);
            }
            if (prefetchJava) {
                MetadataPrefetchItem item;
                item.official = QUrl(javaRuntimesUrl());
                item.category = QStringLiteral("Java 运行时清单");
                item.maxBytes = kMaxBodyBytes;
                item.allowOtherSource = request.allowMetadataSourceSwitch;
                items.append(item);
            }
            MetadataPrefetchOptions metaOptions;
            metaOptions.concurrency = items.size();
            metaOptions.retries = 1;
            metaOptions.retryDelayMs = 200;
            metaOptions.rateLimitDelayMs = 600;
            metaOptions.cancel = cancel;
            const auto batch = downloadMetadataBatch(items, request.source, request.fetch,
                                                     metaOptions);
            int itemIndex = 0;
            if (prefetchVersion) {
                metadataPrefetch.hasVersion = true;
                metadataPrefetch.version = batch.items.at(itemIndex++);
            }
            if (prefetchJava) {
                metadataPrefetch.hasJavaManifest = true;
                metadataPrefetch.javaManifest = batch.items.at(itemIndex++);
                javaManifestMeta = metadataPrefetch.javaManifest;
                hasJavaManifest = true;
            }
        }
        if (cancelledNow()) return returnCancelled();
        InstallPlan plan;
        QString planError;
        if (!buildInstallPlan(request.version, request.fetch, request.cache, request.source,
                              request.gameRoot, request.reuseRoot, &plan, &planError,
                              request.runtime, request.allowMetadataSourceSwitch,
                              &metadataPrefetch)) {
            if (cancelledNow()) return returnCancelled();
            result.plan = plan;
            result.gated = plan.gate.active;
            result.gate = plan.gate;
            if (result.gated) {
                result.error = planError;
                if (!plan.gate.recovery.isEmpty())
                    result.error += QStringLiteral("；可%1")
                                        .arg(plan.gate.recovery.join(QStringLiteral("、")));
                result.error += QStringLiteral("。安装已在读取%1时暂停，没有下载或写入任何文件。")
                                    .arg(plan.gate.category);
                result.ok = false;
                return result;
            }
            return fail(planError);
        }
        // 加载器元数据（Meta/Maven）不在 BMCLAPI 镜像内：锁定 BMCLAPI 时按 09 的
        // 规则暂停并说明，不静默请求官方源；玩家授权仅为元数据换源后才可用。
        bool loaderMetadataGated = false;
        QString loaderMetadataGateError;
        const auto loaderFetch =
            policyLoaderFetch(request.fetch, request.source, request.allowMetadataSourceSwitch,
                              &loaderMetadataGated, &loaderMetadataGateError);
        if (request.loader.valid()) {
            setPhase(QStringLiteral("正在读取 %1 发行版…")
                         .arg(loaderKindName(request.loader.kind)));
            if (!buildLoaderPlan(request.loader, request.version, loaderFetch, request.cache,
                                 request.gameRoot, request.reuseRoot, &plan,
                                 &result.loaderBuild, &planError)) {
                if (cancelledNow()) return returnCancelled();
                if (loaderMetadataGated) {
                    result.ok = false;
                    result.gated = true;
                    result.gate = InstallGate{};
                    result.gate.active = true;
                    result.gate.category = QStringLiteral("加载器元数据");
                    result.gate.locked = request.source.preferred;
                    result.gate.alternative =
                        request.source.preferred == DownloadSource::Official
                            ? DownloadSource::BmclApi
                            : DownloadSource::Official;
                    result.gate.error = planError;
                    result.gate.recovery << QStringLiteral("重试")
                                         << QStringLiteral("仅为加载器元数据临时改用另一来源"
                                                           "（需要你的明确授权）");
                    result.recoveryActions
                        << QStringLiteral("可重试，或仅为加载器元数据临时改用另一来源（文件下载仍遵守锁定）")
                        << QStringLiteral("当前没有下载或写入任何游戏文件");
                    result.error = QStringLiteral("读取 %1 发行版时来源被锁定：%2")
                                       .arg(loaderKindName(request.loader.kind), planError);
                    return result;
                }
                return fail(planError);
            }
            result.loader = request.loader;
        }
        const auto optiFineAutoSource = optiFineAutoSourceFor(request.optifine);
        if (request.optifine.enabled) {
            // Compatibility is verified after the loader build is resolved and before
            // any file is written, so conflicts and undocumented pairs never touch the target.
            const auto resolvedLoaderBuild =
                request.loader.valid() ? result.loaderBuild.build : QString();
            QString optiFineError;
            if (!checkOptiFineBeforeWrites(request, optiFineRelease, resolvedLoaderBuild,
                                           optiFineAutoSource, &optiFineError)) {
                result.ok = false;
                result.error = optiFineError;
                result.recoveryActions.clear();
                result.recoveryActions
                    << QStringLiteral("未下载或写入任何游戏文件，原有实例与存档没有改动")
                    << QStringLiteral("改选有发布方依据的组合，或选择从 OptiFine 官网取得的本地安装包后重试");
                return result;
            }
        }
        result.plan = plan;
        result.versionDirectory = plan.versionDirectory;
        result.javaComponent = plan.javaComponent;
        result.gameArchitecture = plan.gameArchitecture;
        result.translated = plan.translated;
        // 安装清单里的说明（旧版 Java 兜底依据、游戏运行架构与原生库缺项）也要出现
        // 在安装结果里，玩家在完成页面同样能看到。

        result.notes << plan.notes;

        // 版本描述与资源索引是启动流程的输入，先写入目标目录；已存在且校验通过时不动。
        setPhase(QStringLiteral("正在写入版本描述与资源索引…"));
        QString writeError;
        const auto versionFile = QDir(request.gameRoot)
                                     .filePath(QStringLiteral("versions/") + plan.versionId
                                               + QLatin1Char('/') + plan.versionId
                                               + QStringLiteral(".json"));
        if (!fileMatches(versionFile, QString::fromLatin1(hashOf(plan.versionBody)),
                         plan.versionBody.size())
            && !writeFile(versionFile, plan.versionBody, &writeError))
            return fail(writeError);
        const auto indexFile = QDir(request.gameRoot)
                                   .filePath(QStringLiteral("assets/indexes/")
                                             + plan.assetIndexId + QStringLiteral(".json"));
        if (!fileMatches(indexFile, QString::fromLatin1(hashOf(plan.indexBody)),
                         plan.indexBody.size())
            && !writeFile(indexFile, plan.indexBody, &writeError))
            return fail(writeError);

        // 现有游戏目录中校验通过的文件可以链接或复制过来，原目录保持只读。
        if (!request.reuseRoot.isEmpty()
            && QFileInfo(request.reuseRoot).absoluteFilePath()
                != QFileInfo(request.gameRoot).absoluteFilePath()) {
            for (const auto &item : plan.files) {
                const auto target = QDir(request.gameRoot).filePath(item.relativePath);
                if (fileMatches(target, item.sha1, item.size)) continue;
                const auto source = QDir(request.reuseRoot).filePath(item.relativePath);
                if (!fileMatches(source, item.sha1, item.size)) continue;
                if (!reuseExistingFile(source, target, &writeError)) return fail(writeError);
            }
        }

        const bool loaderRequested = request.loader.valid();
        const bool installerLoader = loaderRequested
            && (request.loader.kind == LoaderKind::Forge
                || request.loader.kind == LoaderKind::NeoForge);
        // Java 运行时准备与游戏文件下载互不依赖：提前在后台线程开始（受同一全局连接
        // 预算约束），游戏文件下载完成后合并结果，消除串行等待。
        const int javaRequired =
            qMax(plan.javaMajor, loaderRequested ? result.loaderBuild.requiredJavaMajor : 0);
        const QString javaManagedComponent = loaderRequested ? QString() : plan.javaComponent;
        const bool javaAllowDownload = installerLoader ? request.installJava : true;
        const bool javaWillRun = installerLoader ? true : request.installJava;

        // 运行 Java 准备：只写自己的 outcome，不并发修改 result；在途取消与进度由
        // installJavaRuntime / downloadFiles 处理。
        auto runJavaPrep = [&]() -> JavaPrepOutcome {
            JavaPrepOutcome outcome;
            // 后台线程自己的元数据取消作用域（Java 清单取数在此线程发生）。
            MetadataCancelScope threadCancel(cancel);
            if (cancelledNow()) {
                outcome.cancelled = true;
                outcome.error = QStringLiteral("已取消");
                return outcome;
            }
            auto useRuntime = [&outcome](const JavaRuntime &runtime, bool reused) {
                outcome.runtime = runtime;
                outcome.reused = reused;
                outcome.downloaded = !reused && runtime.source == QStringLiteral("managed");
                outcome.notes << QStringLiteral("使用 Java %1（%2）")
                                     .arg(runtime.version, runtime.directory);
            };
            if (javaRequired <= 0) {
                outcome.notes << QStringLiteral("版本描述未声明 Java 要求，需要手动指定运行时");
                return outcome;
            }
            const auto targetArch = plan.gameArchitecture;
            const auto system = inspectJava(request.systemJava);
            if (system.isValid()
                && compatibleJava(system, javaRequired, targetArch, plan.translated)) {
                useRuntime(system, true);
                outcome.notes << QStringLiteral("优先复用本机 Java %1，系统默认设置不变")
                                     .arg(system.version);
                return outcome;
            }
            const auto managed =
                findManagedJava(request.javaRoot, javaManagedComponent, javaRequired);
            if (managed.isValid()
                && compatibleJava(managed, javaRequired, targetArch, plan.translated)) {
                useRuntime(managed, true);
                return outcome;
            }
            if (!javaAllowDownload || !request.allowJavaDownload) {
                outcome.error =
                    QStringLiteral("缺少 Java %1，需要手动指定或允许下载运行时").arg(javaRequired);
                return outcome;
            }
            QByteArray allBody;
            DownloadSource javaSource = request.source.preferred;
            InstallGate javaGate;
            bool haveManifest = false;
            if (hasJavaManifest) {
                // 使用与版本描述并行预取的 Java 运行时清单，不再重复请求。
                const auto &meta = javaManifestMeta;
                if (meta.ok) {
                    allBody = meta.body;
                    javaSource = meta.source;
                    haveManifest = true;
                } else {
                    javaGate = gateFromMetadata(meta);
                    if (javaGate.active) {
                        outcome.gated = true;
                        outcome.gate = javaGate;
                        outcome.error = QStringLiteral("无法获取 Java 运行时清单：%1；可%2")
                                             .arg(meta.error,
                                                  javaGate.recovery.join(QStringLiteral("、")));
                        return outcome;
                    }
                    outcome.error =
                        QStringLiteral("无法获取 Java 运行时清单：%1").arg(meta.error);
                    return outcome;
                }
            }
            if (!haveManifest) {
                QString fetchError;
                if (!fetchJson(QUrl(javaRuntimesUrl()), QStringLiteral("Java 运行时清单"),
                               request.source, request.fetch, request.allowMetadataSourceSwitch,
                               &allBody, &javaSource, &javaGate, &fetchError)) {
                    if (cancelledNow()) {
                        outcome.cancelled = true;
                        outcome.error = QStringLiteral("已取消");
                        return outcome;
                    }
                    if (javaGate.active) {
                        outcome.gated = true;
                        outcome.gate = javaGate;
                        outcome.error = QStringLiteral("无法获取 Java 运行时清单：%1；可%2")
                                             .arg(fetchError,
                                                  javaGate.recovery.join(QStringLiteral("、")));
                        return outcome;
                    }
                    outcome.error =
                        QStringLiteral("无法获取 Java 运行时清单：%1").arg(fetchError);
                    return outcome;
                }
            }
            if (cancelledNow()) {
                outcome.cancelled = true;
                outcome.error = QStringLiteral("已取消");
                return outcome;
            }
            const auto note = metadataSwitchNote(request.source, javaSource,
                                                 QStringLiteral("Java 运行时清单"));
            if (!note.isEmpty()) outcome.notes << note;
            QString platformError;
            const auto platformKey =
                javaPlatformKey(mcmeta::platformName(), targetArch, &platformError);
            QString parseError;
            const auto entries = parseJavaRuntimes(allBody, platformKey, &parseError);
            JavaRuntimeEntry chosen;
            QString chooseError;
            if (platformKey.isEmpty()) {
                outcome.error = QStringLiteral(
                                    "%1；请手动指定可用的 Java 运行时，或在系统支持转译时改用 x64 组合")
                                    .arg(platformError);
                return outcome;
            }
            if (entries.isEmpty()) {
                outcome.error = parseError;
                return outcome;
            }
            if (!chooseJavaRuntime(entries, javaManagedComponent, javaRequired, &chosen,
                                   &chooseError)) {
                outcome.error = chooseError;
                return outcome;
            }
            JavaInstallRequest javaRequest;
            javaRequest.runtime = chosen;
            javaRequest.javaRoot = request.javaRoot;
            javaRequest.source = request.source;
            javaRequest.fetch = request.download;
            javaRequest.allowMetadataSourceSwitch = request.allowMetadataSourceSwitch;
            javaRequest.downloadOptions = request.downloadOptions;
            javaRequest.downloadOptions.cancel = cancel;
            auto future = installJavaRuntime(
                javaRequest, [&progress](const DownloadProgress &snapshot) {
                    if (progress) progress->update(snapshot);
                });
            future.waitForFinished();
            const auto installed = future.result();
            if (cancelledNow() || installed.cancelled) {
                outcome.cancelled = true;
                outcome.error = QStringLiteral("已取消");
                outcome.local = installed.local;
                outcome.fileOutcomes = installed.fileOutcomes;
                return outcome;
            }
            if (!installed.ok()) {
                if (installed.gated) {
                    outcome.gated = true;
                    outcome.gate.active = true;
                    outcome.gate.category = installed.gateCategory;
                    outcome.gate.locked = request.source.preferred;
                    outcome.gate.alternative =
                        request.source.preferred == DownloadSource::Official
                            ? DownloadSource::BmclApi
                            : DownloadSource::Official;
                    outcome.gate.error = installed.gateError;
                    outcome.gate.recovery = installed.gateRecovery;
                }
                if (installed.paused > 0) {
                    outcome.paused = installed.paused;
                    for (const auto &file : installed.fileOutcomes) {
                        if (!file.paused) continue;
                        outcome.pausedFiles << QStringLiteral("Java：%1").arg(file.label);
                    }
                }
                outcome.local = installed.local;
                outcome.fileOutcomes = installed.fileOutcomes;
                outcome.error = installed.error;
                return outcome;
            }
            useRuntime(installed.runtime, installed.reused);
            outcome.local = installed.local;
            outcome.fileOutcomes = installed.fileOutcomes;
            outcome.notes << installed.notes;
            if (!installed.reused)
                outcome.notes << QStringLiteral("已下载 Java %1 到启动器管理的目录")
                                     .arg(installed.runtime.version);
            return outcome;
        };

        QFuture<JavaPrepOutcome> javaFuture;
        bool javaFutureStarted = false;
        if (javaWillRun) {
            javaFuture = QtConcurrent::run(runJavaPrep);
            javaFutureStarted = true;
        }
        // 任何提前返回（失败或取消）都先等后台 Java 线程收尾，不留残余后台线程。
        struct JavaWaitGuard {
            QFuture<JavaPrepOutcome> *future;
            bool *started;
            ~JavaWaitGuard()
            {
                if (*started && future->isValid()) future->waitForFinished();
            }
        } javaWaitGuard{&javaFuture, &javaFutureStarted};

        setPhase(request.source.locked()
                     ? QStringLiteral("正在下载并校验游戏文件并准备 Java 运行时（锁定来源：%1）")
                           .arg(request.source.name())
                     : QStringLiteral("正在下载并校验游戏文件并准备 Java 运行时（首选来源：%1）")
                           .arg(downloadSourceName(request.source.preferred)));
        DownloadOptions downloadOptions = request.downloadOptions;
        downloadOptions.allowSourceSwitch = request.source.allowsSourceSwitch();
        downloadOptions.cancel = cancel;
        const auto downloads = downloadFiles(
            plan.files, request.gameRoot, request.download, request.source.preferred,
            [&progress](const DownloadProgress &snapshot) {
                if (progress) progress->update(snapshot);
            },
            downloadOptions);
        result.files = plan.files.size();
        result.downloaded = downloads.downloaded;
        result.reused = downloads.reused;
        result.recovered = downloads.recovered;
        result.local = downloads.local;
        result.paused = downloads.paused;
        result.bytes = downloads.reusedBytes + downloads.downloadedBytes;
        result.downloadedBytes = downloads.downloadedBytes;
        result.switched = downloads.switched;
        result.downloadedOfficial = downloads.downloadedOfficial;
        result.downloadedBmclapi = downloads.downloadedBmclapi;
        refreshSourceSummary();
        result.fileOutcomes = downloads.files;
        if (downloads.cancelled || cancelledNow()) {
            // 取消：已完成与断点内容保留，Java 后台线程由 wait guard 收尾。
            result.failures.clear();
            return returnCancelled();
        }
        if (downloads.switched > 0) {
            QStringList switched;
            for (const auto &file : downloads.files) {
                if (!file.switched || file.reused) continue;
                switched << QStringLiteral("%1→%2").arg(file.label,
                                                        downloadSourceName(file.source));
            }
            result.switchedFiles = switched;
            result.notes << (request.source.locked()
                                 ? QStringLiteral("仅为选定文件临时换源：%1（其他文件仍遵守锁定）")
                                 : QStringLiteral("自动换源：%1"))
                                .arg(switched.join(QStringLiteral("，")));
        }
        for (const auto &file : downloads.files) {
            if (!file.paused) continue;
            // 名称与落盘路径一起给出：界面既能认出是哪一个文件，也能定位到目标目录。
            result.pausedFiles << QStringLiteral("%1（%2）").arg(file.label, file.relativePath);
            result.notes << QStringLiteral("已暂停：%1（%2）")
                                .arg(file.label, file.recoveryHint);
        }
        if (downloads.recovered > 0)
            result.notes << QStringLiteral("已恢复 %1 个上次中断的下载（校验通过后生效）")
                                .arg(downloads.recovered);
        if (!downloads.ok()) {
            result.failures = downloads.failures;
            if (downloads.paused > 0) {
                result.recoveryActions.clear();
                result.recoveryActions
                    << QStringLiteral("可重试、为暂停文件选择经 SHA1 校验的本地补件，"
                                      "或仅为该文件临时改用另一来源")
                    << QStringLiteral("其他文件与之后的安装仍遵守%1锁定")
                           .arg(request.source.name())
                    << QStringLiteral("原有游戏实例与存档没有改动，仍可继续启动");
                return fail(QStringLiteral(
                    "%1 个文件因锁定来源缺项暂停：%2。已通过校验的文件保留；"
                    "可重试、为暂停文件选择经 SHA1 校验的本地补件，或仅为该文件临时改用另一来源；"
                    "其他文件与之后的安装仍遵守%3锁定。")
                        .arg(downloads.paused)
                        .arg(result.pausedFiles.join(QStringLiteral("，")))
                        .arg(request.source.name()),
                    false);
            }
            result.recoveryActions.clear();
            result.recoveryActions
                << QStringLiteral("重试安装只会重新取得未完成的 %1 个文件；已通过校验的 %2 个文件会复用")
                       .arg(downloads.failures.size())
                       .arg(downloads.reused + downloads.downloaded)
                << QStringLiteral("若同一来源持续失败，检查网络后重试，或在下载来源设置中"
                                  "切换来源再试（锁定来源时可为该文件临时换源）")
                << QStringLiteral("原有游戏实例与存档没有改动，仍可继续启动");
            return fail(QStringLiteral("%1 个文件未能安装：%2。已通过校验的文件保留，"
                                       "可重新安装只重试这些文件；请检查网络与下载源后重试。")
                            .arg(downloads.failures.size())
                            .arg(downloads.failures.join(QStringLiteral("；"))),
                        false);
        }

        // 合并后台 Java 准备结果（已下载/复用的运行时、暂停项与说明）。
        auto mergeJavaOutcome = [&](const JavaPrepOutcome &outcome) {
            if (outcome.gated) {
                result.gated = true;
                result.gate = outcome.gate;
            }
            if (outcome.paused > 0) {
                result.paused += outcome.paused;
                result.pausedFiles << outcome.pausedFiles;
            }
            result.local += outcome.local;
            result.fileOutcomes += outcome.fileOutcomes;
            if (outcome.runtime.isValid()) {
                result.java = outcome.runtime;
                result.javaReused = outcome.reused;
                result.javaDownloaded = outcome.downloaded;
            }
            result.notes << outcome.notes;
            refreshSourceSummary();
        };
        // 取回后台 Java 结果；取消时返回「已取消」，不当作 Java 失败。
        auto finishJava = [&]() -> QString {
            if (!javaFutureStarted) return {};
            if (!javaFuture.isFinished()) javaFuture.waitForFinished();
            const JavaPrepOutcome outcome = javaFuture.result();
            if (outcome.cancelled || cancelledNow()) {
                result.cancelled = true;
                result.error = QStringLiteral("已取消");
                return QStringLiteral("已取消");
            }
            mergeJavaOutcome(outcome);
            return outcome.error;
        };

        auto reportJavaFailure = [&](const QString &javaError, const QString &message) {
            refreshSourceSummary();
            result.recoveryActions.clear();
            result.recoveryActions
                << QStringLiteral("游戏文件已安装并校验通过，重试安装只会补 Java 运行时")
                << QStringLiteral("可以指定本机已安装的兼容 Java 运行时，或允许下载运行时后重试")
                << QStringLiteral("原有游戏实例与存档没有改动，仍可继续启动");
            result.ok = false;
            result.error = message.arg(javaError);
            if (result.gated)
                result.error += QStringLiteral("。安装已在读取%1时暂停；游戏文件已保留。")
                                    .arg(result.gate.category);
        };

        if (installerLoader) {
            setPhase(QStringLiteral("正在准备 %1 安装器所需的 Java 运行时…")
                         .arg(loaderKindName(request.loader.kind)));
            // Java 运行时已与游戏文件下载并行准备（installJava 为 false 时不为安装器
            // 下载 Java，只接受已满足的运行时）；这里合并结果。
            const QString javaError = finishJava();
            if (!javaError.isEmpty()) {
                if (result.cancelled || cancelledNow()) return returnCancelled();
                reportJavaFailure(
                    javaError,
                    QStringLiteral("原版游戏文件已安装，但 %1 安装器所需的 Java 运行时未就绪：%2")
                        .arg(loaderKindName(request.loader.kind)));
                return result;
            }
        }
        if (cancelledNow()) return returnCancelled();

        // 原版文件就绪后再安装加载器：加载器依赖库与层描述全部成功才切换版本目录，
        // 失败时不会把原版启动当成加载器安装成功。
        if (request.loader.valid()) {
            // 安装器类加载器（Forge/NeoForge）的 Java 已在上方 prepareJava 中按
            // installJava/allowJavaDownload 规则准备；这里直接进入加载器安装。
            setPhase(QStringLiteral("正在安装 %1…")
                         .arg(loaderKindName(request.loader.kind)));
            LoaderInstallContext context;
            context.fetch = loaderFetch;
            context.download = request.download;
            context.source = request.source;
            context.downloadOptions = request.downloadOptions;
            context.downloadOptions.cancel = cancel;
            context.gameRoot = request.gameRoot;
            context.javaRoot = request.javaRoot;
            context.javaExecutable = result.java.executable;
            context.javaMajor = result.java.major;
            context.runInstaller = request.installerRunner;
            // 28 的 Forge+OptiFine 组合测试与 29 的 Forge 安装入口经 forgeInstaller 注入；
            // 23 的 Forge/NeoForge 测试经 installerRunner 注入；都桥接到共享流程。
            context.forgeRunner = request.forgeInstaller;
            context.forgeInstaller = request.forgeInstaller;
            context.verifyInstallerSignature = request.installerSignatureVerifier;
            context.progress = [&progress](const DownloadProgress &snapshot) {
                if (progress) progress->update(snapshot);
            };
            LoaderInstallResult loaderResult;
            QString loaderError;
            if (!installLoaderBuild(result.loaderBuild, context, &loaderResult, &loaderError)) {
                result.ok = false;
                result.failures = loaderResult.failures;
                for (const auto &note : loaderResult.notes) {
                    if (!result.notes.contains(note)) result.notes << note;
                }
                // 暂停/恢复与逐文件结果并入安装结果：界面据此列出暂停的加载器文件，
                // 并允许为其选择本地补件或仅对该文件临时换源（09/10）。
                result.paused += loaderResult.paused;
                result.recovered += loaderResult.recovered;
                result.local += loaderResult.local;
                result.switched += loaderResult.switched;
                result.files += loaderResult.files;
                result.downloaded += loaderResult.downloaded;
                result.reused += loaderResult.reused;
                result.downloadedOfficial += loaderResult.downloadedOfficial;
                result.downloadedBmclapi += loaderResult.downloadedBmclapi;
                result.fileOutcomes += loaderResult.fileOutcomes;
                result.downloadedBytes += loaderResult.downloadedBytes;
                result.bytes += loaderResult.bytes;
                for (const auto &file : loaderResult.fileOutcomes) {
                    if (!file.switched || file.reused) continue;
                    result.switchedFiles << QStringLiteral("%1→%2")
                                                .arg(file.label,
                                                     downloadSourceName(file.source));
                }
                refreshSourceSummary();
                result.notes << QStringLiteral("实际来源：%1").arg(result.sourceSummary);
                for (const auto &file : loaderResult.fileOutcomes) {
                    if (!file.paused) continue;
                    result.pausedFiles << QStringLiteral("%1（%2）")
                                              .arg(file.label, file.relativePath);
                }
                result.recoveryActions.clear();
                if (loaderResult.paused > 0) {
                    result.recoveryActions
                        << QStringLiteral("可重试、为暂停的加载器文件选择经 SHA1 校验的本地补件，"
                                          "或仅为该文件临时改用另一来源")
                        << QStringLiteral("其他文件与之后的安装仍遵守%1锁定")
                               .arg(request.source.name())
                        << QStringLiteral("原版游戏文件已安装并通过校验，原有实例与存档没有改动，"
                                          "仍可继续启动");
                } else {
                    result.recoveryActions
                        << QStringLiteral("重试安装只补未完成的加载器文件，已通过校验的原版与加载器"
                                          "文件会复用")
                        << QStringLiteral("原有游戏实例与存档没有改动，仍可继续启动");
                }
                result.error = QStringLiteral(
                                   "原版游戏文件已安装，但 %1 未就绪：%2")
                                   .arg(loaderKindName(request.loader.kind),
                                        loaderError.isEmpty() ? result.loaderBuild.error
                                                              : loaderError);
                return result;
            }
            result.loaderInstalled = true;
            result.loaderFiles = loaderResult.files;
            result.versionDirectory = loaderResult.versionDirectory;
            result.files = plan.files.size() + loaderResult.files;
            result.downloaded = downloads.downloaded + loaderResult.downloaded;
            result.reused = downloads.reused + loaderResult.reused;
            result.bytes = downloads.reusedBytes + downloads.downloadedBytes + loaderResult.bytes;
            result.downloadedBytes =
                downloads.downloadedBytes + loaderResult.downloadedBytes;
            result.switched += loaderResult.switched;
            result.downloadedOfficial += loaderResult.downloadedOfficial;
            result.downloadedBmclapi += loaderResult.downloadedBmclapi;
            result.local += loaderResult.local;
            result.recovered += loaderResult.recovered;
            result.paused += loaderResult.paused;
            result.fileOutcomes += loaderResult.fileOutcomes;
            for (const auto &file : loaderResult.fileOutcomes) {
                if (!file.switched || file.reused) continue;
                result.switchedFiles << QStringLiteral("%1→%2")
                                            .arg(file.label,
                                                 downloadSourceName(file.source));
            }
            // 清单说明已包含加载器的说明（预览与安装共用），这里只补充尚未出现的。
            for (const auto &note : loaderResult.notes) {
                if (!result.notes.contains(note)) result.notes << note;
            }
            // 加载器依赖库与加载器层描述（启动器本地写入）也计入安装结果。
            const int localWritten = loaderResult.files - loaderResult.reused
                - loaderResult.downloadedOfficial - loaderResult.downloadedBmclapi;
            if (localWritten > 0) {
                result.notes << QStringLiteral("另有 %1 个加载器版本描述由启动器写入，"
                                               "不计入下载来源")
                                    .arg(localWritten);
            }
        }
        refreshSourceSummary();
        result.notes << QStringLiteral("实际来源：%1").arg(result.sourceSummary);

        if (request.installJava && !result.java.isValid()) {
            setPhase(QStringLiteral("正在准备 Java 运行时…"));
            // Java 运行时已与游戏文件下载并行准备；这里合并结果。
            const QString javaError = finishJava();
            if (!javaError.isEmpty()) {
                if (result.cancelled || cancelledNow()) return returnCancelled();
                reportJavaFailure(javaError,
                                  QStringLiteral("游戏文件已安装，但 Java 运行时未就绪：%1"));
                return result;
            }
        }

        // OptiFine：独立安装走官方安装器写入独立版本目录；Forge 组合把官方安装包
        // 作为 Forge 模组放入实例 mods/。两条路径都已在上方完成兼容性核对。
        if (request.optifine.enabled) {
            // Forge 兼容模组组合：Forge 与 NeoForge 1.20.1 都从实例 mods/ 加载
            // 官方安装器产出的已补丁 OptiFine 库。
            const bool forgeCombination = request.loader.valid()
                && (request.loader.kind == LoaderKind::Forge
                    || request.loader.kind == LoaderKind::NeoForge);
            if (request.loader.valid() && !forgeCombination) {
                // 正常情况下已在写入前拦截；这里保留兜底，绝不把未知组合当成成功。
                return fail(QStringLiteral("已拦截：OptiFine 与 %1 的组合没有发布方兼容依据")
                                .arg(loaderKindName(request.loader.kind)), false);
            }
            const auto cacheDirectory =
                QDir(QFileInfo(request.gameRoot).absoluteFilePath())
                    .filePath(QStringLiteral(".launcher/cache"));
            if (forgeCombination) {
                const auto loaderName = loaderKindName(request.loader.kind);
                setPhase(QStringLiteral("正在把 OptiFine 作为 %1 模组安装…").arg(loaderName));
                OptiFineForgeInstallRequest forgeRequest;
                forgeRequest.gameRoot = request.gameRoot;
                forgeRequest.loaderName = loaderName;
                forgeRequest.modsDirectory = request.modsDirectory;
                forgeRequest.javaExecutable = result.java.executable;
                forgeRequest.build = optiFineRelease;
                forgeRequest.autoSource = optiFineAutoSource;
                forgeRequest.cacheDirectory = cacheDirectory;
                forgeRequest.packagePath = request.optifine.packagePath;
                forgeRequest.download = request.download;
                forgeRequest.runInstaller = request.optifineInstaller;
                forgeRequest.progress = [&progress](const QString &phase) {
                    if (progress) progress->setPhase(phase);
                };
                OptiFineForgeInstallResult installed;
                QString installError;
                if (!installOptiFineForForge(forgeRequest, &installed, &installError)) {
                    result.ok = false;
                    result.failures = installed.issues;
                    result.notes << installed.notes;
                    result.error = QStringLiteral("%1 已安装，但 OptiFine 组合未就绪：%2")
                                       .arg(loaderName, installError);
                    return result;
                }
                result.optiFineInstalled = true;
                result.optiFineStandalone = false;
                result.optiFineBuild = installed.build;
                result.optiFineFullId = installed.fullId;
                result.optiFineVersionDirectory = installed.versionDirectory;
                result.optiFineModSource = installed.packagePath;
                result.optiFineModFileName = installed.fileName;
                result.optiFineModPlaced = installed.placed;
                result.optiFineModPath = installed.modPath;
                result.optiFinePackageSha1 = installed.packageSha1;
                result.optiFinePackageBytes = installed.packageBytes;
                result.notes << installed.notes;
                result.notes << QStringLiteral("组合组件：%1 %2 + OptiFine %3（官方 %4 兼容模组形式）")
                                    .arg(loaderName, result.loaderBuild.build, installed.build,
                                         loaderName);
                if (!installed.placed && !installed.packagePath.isEmpty())
                    result.modPlacements.append(ModFilePlacement{installed.packagePath,
                                                                 installed.fileName,
                                                                 installed.packageSha1,
                                                                 installed.packageBytes});
                if (installed.placed) result.files += 1;
                if (installed.downloaded) {
                    result.downloaded += 1;
                    result.downloadedBytes += installed.packageBytes;
                }
                InstallCategory packageCategory;
                packageCategory.name = QStringLiteral("OptiFine 安装包（%1 模组）").arg(loaderName);
                packageCategory.count = 1;
                packageCategory.bytes = installed.packageBytes > 0 ? installed.packageBytes : 0;
                packageCategory.reusable = 0;
                packageCategory.reusableBytes = 0;
                result.plan.categories.append(packageCategory);
                InstallCategory productCategory;
                productCategory.name = QStringLiteral("OptiFine 安装产物");
                productCategory.count = 4;
                productCategory.bytes = 0;
                result.plan.categories.append(productCategory);
                if (installed.placed) {
                    InstallCategory placedCategory;
                    placedCategory.name = QStringLiteral("OptiFine 模组放置");
                    placedCategory.count = 1;
                    result.plan.categories.append(placedCategory);
                }
            } else {
                if (result.java.executable.isEmpty())
                    return fail(QStringLiteral(
                        "OptiFine 独立安装需要可用的 Java 运行时，但本次安装未准备 Java"), false);
                setPhase(QStringLiteral("正在安装 OptiFine…"));
                OptiFinePlanRequest optiFineRequest;
                optiFineRequest.gameRoot = request.gameRoot;
                optiFineRequest.build = optiFineRelease;
                optiFineRequest.autoSource = optiFineAutoSource;
                optiFineRequest.cacheDirectory = cacheDirectory;
                OptiFineInstallPlan optiFinePlan;
                QString optiFinePlanError;
                if (!buildOptiFineInstallPlan(optiFineRequest, &optiFinePlan, &optiFinePlanError)) {
                    result.ok = false;
                    result.error = QStringLiteral("游戏文件已安装，但 OptiFine 未就绪：%1")
                                       .arg(optiFinePlanError);
                    return result;
                }
                OptiFineInstallSetup setup;
                setup.javaExecutable = result.java.executable;
                setup.packagePath = request.optifine.packagePath;
                setup.download = request.download;
                setup.runInstaller = request.optifineInstaller;
                setup.progress = [&progress](const QString &phase) {
                    if (progress) progress->setPhase(phase);
                };
                OptiFineInstallResult installed;
                QString installError;
                if (!installOptiFine(optiFinePlan, setup, &installed, &installError)) {
                    result.ok = false;
                    result.failures = installed.issues;
                    result.notes << installed.notes;
                    result.error = QStringLiteral("游戏文件已安装，但 OptiFine 未就绪：%1")
                                       .arg(installError);
                    return result;
                }
                result.optiFineInstalled = true;
                result.optiFineStandalone = true;
                result.optiFineBuild = optiFineRelease.build;
                result.optiFineFullId = installed.fullId;
                result.optiFineVersionDirectory = installed.versionDirectory;
                result.optiFinePackageSha1 = installed.packageSha1;
                result.optiFinePackageBytes = installed.packageBytes;
                result.versionDirectory = installed.versionDirectory;
                result.files += installed.generatedFiles.size();
                result.notes << installed.notes;
                if (installed.downloaded) {
                    result.downloaded += 1;
                    result.downloadedBytes += installed.packageBytes;
                }
                InstallCategory packageCategory;
                packageCategory.name = QStringLiteral("OptiFine 安装包");
                packageCategory.count = 1;
                packageCategory.bytes = installed.packageBytes > 0 ? installed.packageBytes : 0;
                packageCategory.reusable = installed.reusedPackage ? 1 : 0;
                packageCategory.reusableBytes = installed.reusedPackage ? packageCategory.bytes : 0;
                result.plan.categories.append(packageCategory);
                InstallCategory productCategory;
                productCategory.name = QStringLiteral("OptiFine 安装产物");
                productCategory.count = installed.generatedFiles.size();
                result.plan.categories.append(productCategory);
                result.notes << QStringLiteral(
                    "安装清单：Minecraft %1 · OptiFine %2（%3）· 安装包 SHA1 %4 / %5 字节；"
                    "安装产物 %6 个，版本目录 versions/%7")
                    .arg(optiFineRelease.gameVersion, optiFineRelease.build,
                         optiFineRelease.displayName.isEmpty() ? optiFineRelease.optiFineVersion()
                                                               : optiFineRelease.displayName,
                         installed.packageSha1, QString::number(installed.packageBytes))
                    .arg(installed.generatedFiles.size())
                    .arg(installed.fullId);
            }
        }

        result.ok = true;
        return result;
    });
}
