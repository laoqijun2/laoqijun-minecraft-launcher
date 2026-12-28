#include "packcontroller.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QUrl>
#include <QtConcurrentRun>

namespace {

QString localPath(const QString &path)
{
    const QUrl url(path);
    if (url.isLocalFile()) return url.toLocalFile();
    return QDir::isAbsolutePath(path) ? path : QString();
}

QVariantMap describe(const packs::Manifest &m)
{
    if (m.minecraft.isEmpty()) return {};
    return {{"name", m.name}, {"format", m.format}, {"icon", m.icon}, {"version", m.version},
            {"description", m.description}, {"minecraft", m.minecraft}, {"loader", m.loader},
            {"loaderVersion", m.loaderVersion}, {"warnings", m.warnings}};
}

QVariantList rows(const QList<packs::Selection> &items)
{
    QVariantList result;
    result.reserve(items.size());
    for (const auto &entry : items) {
        const auto &f = entry.file;
        const auto title = !f.title.isEmpty() ? f.title : !f.path.isEmpty() ? f.path
            : QStringLiteral("%1 · %2 / %3").arg(f.platform, f.projectId, f.versionId);
        result.append(QVariantMap{{"index", int(result.size())}, {"path", f.path}, {"title", title},
            {"platform", f.platform}, {"projectId", f.projectId}, {"versionId", f.versionId},
            {"required", f.required}, {"selected", entry.selected}, {"local", !f.source.isEmpty()},
            {"isMod", entry.isMod}, {"missing", !entry.error.isEmpty()}, {"error", entry.error},
            {"replacement", entry.replacement}, {"size", f.size}});
    }
    return result;
}

bool validIndex(const packs::Preview &preview, int index)
{
    return index >= 0 && index < preview.entries.size();
}

} // namespace

PackController::PackController(QObject *parent) : QObject(parent)
{
    // Catalog and game installation use the global Qt pool. Keep the coordinator separate.
    pool.setMaxThreadCount(1);
}

PackController::~PackController()
{
    if (token) token->cancel();
    pool.waitForDone();
}

QVariantMap PackController::preview() const { return describe(source.manifest); }
QVariantList PackController::entries() const { return rows(source.entries); }
QVariantList PackController::exportItems() const { return rows(output.entries); }

QVariantMap PackController::exportInfo() const
{
    auto info = describe(output.manifest);
    if (!info.isEmpty()) info.insert("instanceId", exportId);
    return info;
}

bool PackController::fail(const QString &reason)
{
    failure = reason;
    emit errorChanged();
    return false;
}

bool PackController::canWrite()
{
    if (working) return false;
    const QString problem = guard ? guard() : QString();
    return problem.isEmpty() || fail(problem);
}

void PackController::started(const QString &label)
{
    working = true;
    fraction = -1;
    message = label;
    failure.clear();
    emit busyChanged();
    emit errorChanged();
    emit progressChanged();
}

void PackController::finished(const QString &status, const QString &error)
{
    token.reset();
    working = false;
    creating = false;
    message = status;
    failure = error;
    fraction = error.isEmpty() ? 1 : -1;
    emit errorChanged();
    emit progressChanged();
    emit busyChanged();
}

void PackController::run(const QString &label, Work work, Done done)
{
    packs::Context ctx;
    ctx.cancel = token = std::make_shared<DownloadCancel>();
    ctx.policy = setup.install.source;
    ctx.curseKey = qEnvironmentVariable("CURSEFORGE_API_KEY").trimmed();
    ctx.progress = [this, current = token, timer = QElapsedTimer()](const QString &text, qint64 n, qint64 total) mutable {
        if (timer.isValid() && total > 0 && n < total && timer.elapsed() < 75) return;
        timer.start();
        QMetaObject::invokeMethod(this, [this, current, text, n, total] {
            if (current != token || current->isCancelled()) return;
            fraction = total > 0 ? qBound(0., double(n) / double(total), 1.) : -1;
            message = text;
            emit progressChanged();
        }, Qt::QueuedConnection);
    };
    started(label);
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, done] {
        auto result = watcher->result();
        watcher->deleteLater();
        if (token->isCancelled()) {
            finished(QStringLiteral("任务已取消"), QStringLiteral("已取消，原始文件未改变。"));
            return;
        }
        done(result);
    });
    watcher->setFuture(QtConcurrent::run(&pool, [work, ctx] { return work(ctx); }));
}

void PackController::schedulePreviewChanged()
{
    if (previewNotifyPending) return;
    previewNotifyPending = true;
    QMetaObject::invokeMethod(this, [this] {
        if (!previewNotifyPending) return;
        previewNotifyPending = false;
        emit previewChanged();
    }, Qt::QueuedConnection);
}

void PackController::scheduleExportChanged()
{
    if (exportNotifyPending) return;
    exportNotifyPending = true;
    QMetaObject::invokeMethod(this, [this] {
        if (!exportNotifyPending) return;
        exportNotifyPending = false;
        emit exportChanged();
    }, Qt::QueuedConnection);
}

void PackController::cancel()
{
    if (!working) return;
    if (token) token->cancel();
    message = QStringLiteral("正在取消…");
    emit progressChanged();
    if (creating && cancelCreate) cancelCreate();
}

void PackController::reset()
{
    if (working) return;
    source = {};
    emit previewChanged();
    message.clear();
    failure.clear();
    fraction = -1;
    emit progressChanged();
    emit errorChanged();
}

void PackController::setCreator(std::function<bool()> start, std::function<void()> stop,
                                std::function<QString()> lastError)
{
    create = std::move(start);
    cancelCreate = std::move(stop);
    createError = std::move(lastError);
}

bool PackController::createInstance(const QString &name, const QString &group, const QString &icon)
{
    if (!canWrite()) return false;
    if (name.trimmed().isEmpty() || name.trimmed().size() > 48) return fail(QStringLiteral("请输入 1 至 48 个字符的实例名。"));
    pending = {};
    pending.name = name.trimmed();
    pending.group = group.trimmed();
    pending.icon = icon.trimmed();
    creating = true;
    started(QStringLiteral("正在安装所选版本…"));
    if (create && create()) return true;
    if (working) {
        // 安装未能开始（版本/加载器尚未就绪，或目录暂时不可用）：转达下载控制器的具体原因，
        // 不把它替换成笼统提示，玩家才知道该选版本、等预览还是切换目录。
        QString reason = createError ? createError().trimmed() : QString();
        if (reason.isEmpty()) reason = QStringLiteral("请确认所选版本和加载器已可安装。");
        finished({}, reason);
    }
    return false;
}

void PackController::finishCreation(const InstallResult &result, const QString &error)
{
    if (!creating) return;
    // 取消与在途任务保持同一口径：不创建实例、不报成安装失败，原始文件保留断点。
    if (result.cancelled) {
        finished(QStringLiteral("任务已取消"), QStringLiteral("已取消，原始文件未改变。"));
        return;
    }
    if (!result.ok || !error.isEmpty()) {
        finished({}, error.isEmpty() ? QStringLiteral("本次安装未完成。") : error);
        return;
    }
    pending.versionDirectory = result.versionDirectory;
    pending.javaExecutable = result.java.executable;
    QString reason;
    InstanceStore store;
    store.load();
    const auto previous = store.selected().id;
    auto item = store.create(pending, &reason);
    for (const auto &placement : result.modPlacements) {
        if (!item.isValid()) break;
        const QFileInfo from(placement.sourcePath);
        if (!packs::safePath(placement.fileName) || placement.fileName.contains('/')
            || !packs::copyFile(from.absolutePath(), from.fileName(), item.directory,
                                "mods/" + placement.fileName, {}, &reason)) {
            store.remove(item.id);
            if (!previous.isEmpty()) store.select(previous);
            if (reason.isEmpty()) reason = QStringLiteral("无法安装组合模组。");
            item = {};
        }
    }
    finished(item.isValid() ? QStringLiteral("已创建 %1").arg(item.name) : QString(), reason);
    if (item.isValid()) emit created(item.id);
}

bool PackController::inspectSource(const QString &input)
{
    if (working) return false;
    reset();
    if (input.trimmed().isEmpty()) return fail(QStringLiteral("请选择整合包文件、文件夹或 HTTPS 直链。"));
    run(QStringLiteral("读取整合包…"), [input](const packs::Context &ctx) {
        Result r;
        r.data = packs::inspectSource(input.trimmed(), ctx, &r.error);
        return r;
    }, [this](Result &r) {
        if (r.error.isEmpty() && r.data.root.isEmpty()) r.error = QStringLiteral("无法读取整合包。");
        source = std::move(r.data);
        finished(r.error.isEmpty() ? QStringLiteral("请确认要导入的内容。") : QString(), r.error);
        emit previewChanged();
    });
    return true;
}

void PackController::setSelected(int index, bool enabled)
{
    if (working || !validIndex(source, index)) return;
    auto &entry = source.entries[index];
    if (entry.file.source.isEmpty() && entry.file.required && !enabled) return;
    if (entry.selected == enabled) return;
    entry.selected = enabled;
    if (!enabled) entry.error.clear();
    schedulePreviewChanged();
}

void PackController::replaceFile(int index, const QString &url)
{
    if (working || !validIndex(source, index)) return;
    auto &entry = source.entries[index];
    if (!entry.file.source.isEmpty()) return;
    const auto path = localPath(url);
    if (!url.isEmpty() && (!QFileInfo(path).isFile() || QFileInfo(path).isSymLink())) {
        fail(QStringLiteral("请选择可读取的本地文件。"));
        return;
    }
    entry.replacement = path;
    entry.selected = true;
    entry.error.clear();
    emit previewChanged();
}

bool PackController::importPack(const QString &name, const QString &group, const QString &icon)
{
    if (!canWrite()) return false;
    if (source.root.isEmpty()) return fail(QStringLiteral("请先读取整合包。"));
    const QString displayName = name.trimmed().isEmpty() ? source.manifest.name : name.trimmed();
    if (displayName.size() > 48) return fail(QStringLiteral("实例名不能超过 48 个字符。"));
    run(QStringLiteral("准备新实例…"), [data = source, env = setup](const packs::Context &ctx) {
        Result r;
        r.data = data;
        r.prepared = packs::prepare(&r.data, env, ctx, &r.error);
        if (!r.prepared.staging && r.error.isEmpty()) r.error = QStringLiteral("整合包准备失败。");
        return r;
    }, [this, displayName, group, icon](Result &r) {
        source = std::move(r.data);
        GameInstance item;
        // 只有准备阶段完整成功（有暂存实例）才提交；准备失败时已经给出缺件/校验原因，
        // 不能再用一个空的版本目录去调用 commit 把原来的错误覆盖成「找不到游戏版本目录」。
        if (r.prepared.staging && r.error.isEmpty()) {
            InstanceRequest request;
            request.versionDirectory = r.prepared.versionDirectory;
            request.javaExecutable = r.prepared.java;
            request.name = displayName;
            request.group = group.trimmed();
            request.icon = icon.trimmed().isEmpty() ? source.manifest.icon : icon.trimmed();
            InstanceStore store;
            item = packs::commit(store, request, r.prepared, &r.error);
        }
        if (item.isValid()) source = {};
        finished(item.isValid() ? QStringLiteral("已导入 %1").arg(item.name) : QString(), r.error);
        emit previewChanged();
        if (item.isValid()) emit imported(item.id);
    });
    return true;
}

bool PackController::prepareExport(const QString &id)
{
    if (working) return false;
    InstanceStore store;
    store.load();
    const auto item = store.instance(id);
    exportId = id;
    output = {};
    emit exportChanged();
    if (!item.isValid()) return fail(QStringLiteral("找不到选定的实例。"));
    run(QStringLiteral("读取实例目录…"), [item](const packs::Context &) {
        Result r;
        r.data = packs::forExport(item, &r.error);
        return r;
    }, [this](Result &r) {
        output = std::move(r.data);
        finished({}, r.error);
        emit exportChanged();
    });
    return true;
}

bool PackController::exportValid()
{
    if (working) return false;
    InstanceStore store;
    store.load();
    const auto instance = store.instance(exportId);
    const QFileInfo root(output.root);
    if (!instance.isValid() || !root.isDir() || root.isSymLink()
        || root.absoluteFilePath() != instance.directory) return fail(QStringLiteral("请重新打开要导出的实例。"));
    return true;
}

void PackController::selectExport(int index, bool enabled)
{
    if (working || !validIndex(output, index) || output.entries.at(index).selected == enabled) return;
    output.entries[index].selected = enabled;
    scheduleExportChanged();
}

void PackController::setModIds(int index, const QString &platform, const QString &projectId, const QString &versionId)
{
    if (working || !validIndex(output, index) || !output.entries.at(index).isMod) return;
    auto &f = output.entries[index].file;
    const auto key = platform.trimmed().toLower();
    if (f.platform == key && f.projectId == projectId.trimmed() && f.versionId == versionId.trimmed()) return;
    f.platform = key;
    f.projectId = projectId.trimmed();
    f.versionId = versionId.trimmed();
    f.alternateProjectId.clear();
    f.alternatePlatform.clear();
    f.alternateVersionId.clear();
    emit exportChanged();
}

bool PackController::identifyMods()
{
    if (!exportValid()) return false;
    run(QStringLiteral("按文件指纹查找模组…"), [data = output](const packs::Context &ctx) {
        Result r;
        r.data = data;
        int matched = 0, unknown = 0;
        for (int i = 0; i < r.data.entries.size() && !ctx.cancelled(); ++i) {
            auto &row = r.data.entries[i];
            if (!row.isMod || row.selected || (!row.file.projectId.isEmpty() && !row.file.versionId.isEmpty())) continue;
            const auto path = data.root + "/" + row.file.path;
            if (ctx.progress) ctx.progress(QStringLiteral("识别 %1").arg(row.file.path), i, r.data.entries.size());
            packs::File identified = row.file;
            if (!QFileInfo(data.root + "/mods").isSymLink() && !QFileInfo(path).isSymLink()
                && packs::identify(path, &identified, ctx, &row.error)) {
                identified.path = row.file.path;
                row.file = identified;
                ++matched;
            } else {
                ++unknown;
            }
        }
        r.status = QStringLiteral("已识别 %1 个，%2 个需手填 ID 或勾选随包保存。").arg(matched).arg(unknown);
        return r;
    }, [this](Result &r) {
        output = std::move(r.data);
        finished(r.status, r.error);
        emit exportChanged();
    });
    return true;
}

bool PackController::exportPack(const QString &url, const QString &name, const QString &icon,
                                const QString &description, const QString &version)
{
    if (!exportValid()) return false;
    QString path = localPath(url);
    if (path.isEmpty()) return fail(QStringLiteral("请先选择本地保存位置。"));
    if (!path.endsWith(".7z", Qt::CaseInsensitive)) path += ".7z";
    auto &m = output.manifest;
    m.name = name.trimmed();
    m.icon = icon.trimmed();
    m.description = description;
    m.version = version.trimmed();
    run(QStringLiteral("正在压缩整合包…"), [data = output, path](const packs::Context &ctx) {
        Result r;
        if (!packs::exportSelected(data, path, ctx, &r.error) && r.error.isEmpty())
            r.error = QStringLiteral("导出失败，请检查保存位置。");
        return r;
    }, [this, path](Result &r) {
        finished(r.error.isEmpty() ? QStringLiteral("已导出 %1").arg(path) : QString(), r.error);
        if (r.error.isEmpty()) emit exported(path);
    });
    return true;
}
