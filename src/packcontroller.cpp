#include "packcontroller.h"
#include "i18n.h"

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
            : i18n::text("packio.controller.entry.title.format").arg(f.platform, f.projectId, f.versionId);
        QVariantMap row{{"index", int(result.size())}, {"path", f.path}, {"title", title},
            {"platform", f.platform}, {"projectId", f.projectId}, {"versionId", f.versionId},
            {"required", f.required}, {"selected", entry.selected}, {"local", !f.source.isEmpty()},
            {"isMod", entry.isMod}, {"missing", !entry.error.isEmpty()}, {"error", entry.error},
            {"replacement", entry.replacement}, {"size", f.size},
            // 导出树字段（导入预览按缺省值保持扁平兼容）：精确相对路径、层级、目录、半选、模式、补丁行。
            {"depth", entry.depth}, {"isDir", entry.isDir}, {"partial", entry.partial},
            {"mode", entry.mode}, {"isPatch", entry.isPatch}, {"componentKind", f.componentKind},
            {"sha256", f.sha256}};
        result.append(row);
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
    if (!info.isEmpty()) {
        info.insert("instanceId", exportId);
        // 组件方案的只读副本（game.txt 的 components= 单行 JSON），供界面展示已有组件。
        info.insert("componentPlan", output.manifest.componentPlan);
    }
    return info;
}

QVariantMap PackController::snapshot(const i18n::Message &value, qint64 token) const
{
    if (token == 0 || value.isEmpty()) return {};
    return {{QStringLiteral("token"), token}, {QStringLiteral("text"), value.render()}};
}

qint64 PackController::retainMessage(const i18n::Message &value)
{
    if (value.isEmpty()) return 0;
    const qint64 next = nextMessageToken++;
    retainedMessages.insert(next, value);
    while (retainedMessages.size() > 128) retainedMessages.erase(retainedMessages.begin());
    return next;
}

void PackController::setState(i18n::Message &slot, qint64 &token, const i18n::Message &value)
{
    slot = value;
    token = retainMessage(value);
}

QVariantMap PackController::statusMessage() const { return snapshot(message, messageToken); }
QVariantMap PackController::errorMessage() const { return snapshot(failure, failureToken); }

QString PackController::messageText(qint64 token) const
{
    const auto found = retainedMessages.constFind(token);
    return found == retainedMessages.constEnd() ? QString() : found->render();
}

bool PackController::fail(const i18n::Message &error)
{
    setState(failure, failureToken, error);
    emit errorChanged();
    return false;
}

bool PackController::canWrite()
{
    if (working) return false;
    const QString problem = guard ? guard() : QString();
    return problem.isEmpty() || fail(i18n::Message::raw(problem));
}

void PackController::started(const i18n::Message &label)
{
    working = true;
    fraction = -1;
    setState(message, messageToken, label);
    setState(failure, failureToken, i18n::Message());
    emit busyChanged();
    emit errorChanged();
    emit progressChanged();
}

void PackController::finished(const i18n::Message &status, const i18n::Message &error)
{
    token.reset();
    working = false;
    creating = false;
    setState(message, messageToken, status);
    setState(failure, failureToken, error);
    fraction = error.isEmpty() ? 1 : -1;
    emit errorChanged();
    emit progressChanged();
    emit busyChanged();
}

void PackController::run(const i18n::Message &label, Work work, Done done)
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
            setState(message, messageToken, i18n::Message::raw(text));
            emit progressChanged();
        }, Qt::QueuedConnection);
    };
    started(label);
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, done] {
        auto result = watcher->result();
        watcher->deleteLater();
        if (token->isCancelled()) {
            finished(i18n::message("packio.controller.cancel.title"),
                     i18n::message("packio.controller.cancel.detail"));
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
    setState(message, messageToken, i18n::message("packio.controller.cancelling"));
    emit progressChanged();
    if (creating && cancelCreate) cancelCreate();
}

void PackController::reset()
{
    if (working) return;
    source = {};
    emit previewChanged();
    setState(message, messageToken, i18n::Message());
    setState(failure, failureToken, i18n::Message());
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
    if (name.trimmed().isEmpty() || name.trimmed().size() > 48)
        return fail(i18n::message("packio.controller.instance.nameInvalid"));
    pending = {};
    pending.name = name.trimmed();
    pending.group = group.trimmed();
    pending.icon = icon.trimmed();
    creating = true;
    started(i18n::message("packio.controller.install.starting"));
    if (create && create()) return true;
    if (working) {
        // 安装未能开始（版本/加载器尚未就绪，或目录暂时不可用）：转达下载控制器的具体原因，
        // 不把它替换成笼统提示，玩家才知道该选版本、等预览还是切换目录。
        QString reason = createError ? createError().trimmed() : QString();
        finished({}, reason.isEmpty()
                     ? i18n::message("packio.controller.install.notAvailable")
                     : i18n::Message::raw(reason));
    }
    return false;
}

void PackController::finishCreation(const InstallResult &result, const QString &error)
{
    if (!creating) return;
    // 取消与在途任务保持同一口径：不创建实例、不报成安装失败，原始文件保留断点。
    if (result.cancelled) {
        finished(i18n::message("packio.controller.cancel.title"),
                 i18n::message("packio.controller.cancel.detail"));
        return;
    }
    if (!result.ok || !error.isEmpty()) {
        finished({}, error.isEmpty() ? i18n::message("packio.controller.install.incomplete")
                                     : i18n::Message::raw(error));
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
            if (reason.isEmpty()) reason = i18n::text("packio.controller.install.modPlacementFailed");
            item = {};
        }
    }
    finished(item.isValid()
                 ? i18n::message("packio.controller.install.created", {item.name})
                 : i18n::Message(),
             reason.isEmpty() ? i18n::Message() : i18n::Message::raw(reason));
    if (item.isValid()) emit created(item.id);
}

bool PackController::inspectSource(const QString &input)
{
    if (working) return false;
    reset();
    if (input.trimmed().isEmpty()) return fail(i18n::message("packio.controller.import.sourceRequired"));
    run(i18n::message("packio.controller.import.reading"), [input](const packs::Context &ctx) {
        Result r;
        r.data = packs::inspectSource(input.trimmed(), ctx, &r.error);
        if (r.error.isEmpty() && r.data.root.isEmpty())
            r.keyedError = i18n::message("packio.controller.import.unreadable");
        return r;
    }, [this](Result &r) {
        source = std::move(r.data);
        const i18n::Message error = !r.error.isEmpty() ? i18n::Message::raw(r.error) : r.keyedError;
        finished(error.isEmpty() ? i18n::message("packio.controller.import.confirmContent") : i18n::Message(), error);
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
        fail(i18n::message("packio.controller.import.localFileRequired"));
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
    if (source.root.isEmpty()) return fail(i18n::message("packio.controller.import.previewRequired"));
    const QString displayName = name.trimmed().isEmpty() ? source.manifest.name : name.trimmed();
    if (displayName.size() > 48) return fail(i18n::message("packio.controller.import.nameTooLong"));
    run(i18n::message("packio.controller.import.preparing"), [data = source, env = setup](const packs::Context &ctx) {
        Result r;
        r.data = data;
        r.prepared = packs::prepare(&r.data, env, ctx, &r.error);
        if (!r.prepared.staging && r.error.isEmpty())
            r.keyedError = i18n::message("packio.controller.import.prepareFailed");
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
            // 导入准备阶段得到的组件方案（补丁/替换/OptiFine/LWJGL）随创建请求写入实例索引。
            request.components = r.prepared.components;
            item = packs::commit(store, request, r.prepared, &r.error);
        }
        if (item.isValid()) source = {};
        const i18n::Message error = !r.error.isEmpty() ? i18n::Message::raw(r.error) : r.keyedError;
        finished(item.isValid()
                     ? i18n::message("packio.controller.import.imported", {item.name})
                     : i18n::Message(),
                 error);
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
    if (!item.isValid()) return fail(i18n::message("packio.controller.export.instanceNotFound"));
    run(i18n::message("packio.controller.export.reading"), [item](const packs::Context &) {
        Result r;
        r.data = packs::forExport(item, &r.error);
        return r;
    }, [this](Result &r) {
        output = std::move(r.data);
        finished({}, r.error.isEmpty() ? i18n::Message() : i18n::Message::raw(r.error));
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
        || root.absoluteFilePath() != instance.directory)
        return fail(i18n::message("packio.controller.export.reopenInstance"));
    return true;
}

namespace {

// ---- 导出树控制器辅助：目录递归、三态汇总与「模组减法」 ----
// 约定：selected=true 表示随包；未选中的 mods/ 下启用 .jar（含嵌套）默认 manifest，
// 其余日录/文件为 exclude；显式排除用 mode=exclude 与 manifest 区分。
// mods 子树是「减法」区域：整目录随包只包含启用的 .jar，.disabled 与其他文件仍不导出；
// 目录状态也只由其中的 .jar 决定，这样勾选 mods 目录时显示为「整个目录随包」而不是半选。

bool exportUnderDir(const QString &path, const QString &dir)
{
    return path.startsWith(dir + QLatin1Char('/'));
}

bool exportModsArea(const QString &path)
{
    return path == QLatin1String("mods") || path.startsWith(QLatin1String("mods/"));
}

bool exportDirIsLeaf(const QList<packs::Selection> &entries, int index)
{
    return index + 1 >= entries.size()
        || !exportUnderDir(entries.at(index + 1).file.path, entries.at(index).file.path);
}

void setExportFileMode(packs::Selection &entry, const QString &mode)
{
    if (entry.isPatch) {
        entry.selected = mode == QLatin1String("bundle");
        entry.mode = entry.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
        return;
    }
    if (mode == QLatin1String("bundle")) {
        entry.selected = true;
        entry.mode = QStringLiteral("bundle");
    } else if (mode == QLatin1String("manifest") && entry.isMod) {
        entry.selected = false;
        entry.mode = QStringLiteral("manifest");
    } else {
        entry.selected = false;
        entry.mode = QStringLiteral("exclude");
    }
}

void recomputeExportDir(QList<packs::Selection> &entries, int index)
{
    auto &dir = entries[index];
    const QString base = dir.file.path;
    if (exportDirIsLeaf(entries, index)) {
        dir.partial = false;
        dir.mode = dir.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
        return;
    }
    if (exportModsArea(base)) {
        bool any = false, all = true, anyBundle = false, anyManifest = false;
        for (int i = index + 1; i < entries.size(); ++i) {
            const auto &e = entries.at(i);
            if (!exportUnderDir(e.file.path, base)) break;
            if (e.isDir || e.isPatch || !e.isMod) continue;
            any = true;
            const bool bundle = e.selected || e.mode == QLatin1String("bundle");
            all = all && bundle;
            anyBundle = anyBundle || bundle;
            anyManifest = anyManifest || e.mode == QLatin1String("manifest");
        }
        dir.selected = any && all;
        dir.partial = any && anyBundle && !dir.selected;
        dir.mode = dir.selected ? QStringLiteral("bundle")
            : ((dir.partial || anyManifest) ? QStringLiteral("manifest") : QStringLiteral("exclude"));
        return;
    }
    bool all = true, any = false, anyManifest = false;
    for (int i = index + 1; i < entries.size(); ++i) {
        const auto &e = entries.at(i);
        if (!exportUnderDir(e.file.path, base)) break;
        bool bundle = false;
        if (e.isDir) {
            // 子目录先于父目录汇总；半选的子目录不算全部随包。
            bundle = e.selected && !e.partial;
            if (e.selected || e.partial) any = true;
            anyManifest = anyManifest || e.mode == QLatin1String("manifest");
        } else {
            bundle = e.selected || e.mode == QLatin1String("bundle");
            any = any || bundle;
            anyManifest = anyManifest || e.mode == QLatin1String("manifest");
        }
        all = all && bundle;
    }
    dir.selected = all;
    dir.partial = any && !dir.selected;
    dir.mode = dir.selected ? QStringLiteral("bundle")
        : ((dir.partial || anyManifest) ? QStringLiteral("manifest") : QStringLiteral("exclude"));
}

// 变更某行后刷新子树内目录（先深后浅）与祖先目录。
void refreshExportDirs(QList<packs::Selection> &entries, int index)
{
    const QString path = entries.at(index).file.path;
    if (entries.at(index).isDir) {
        for (int i = int(entries.size()) - 1; i > index; --i)
            if (entries.at(i).isDir && exportUnderDir(entries.at(i).file.path, path))
                recomputeExportDir(entries, i);
        recomputeExportDir(entries, index);
    }
    for (int i = index - 1; i >= 0; --i)
        if (entries.at(i).isDir && exportUnderDir(path, entries.at(i).file.path))
            recomputeExportDir(entries, i);
}

// 对目录（或单行）应用 bundle / manifest / exclude。
void applyExportMode(QList<packs::Selection> &entries, int index, const QString &target)
{
    auto &root = entries[index];
    if (root.isPatch || !root.isDir) {
        setExportFileMode(root, target);
        refreshExportDirs(entries, index);
        return;
    }
    const QString base = root.file.path;
    if (exportDirIsLeaf(entries, index)) {
        root.selected = target == QLatin1String("bundle");
        root.partial = false;
        root.mode = root.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
        refreshExportDirs(entries, index);
        return;
    }
    for (int i = index + 1; i < entries.size(); ++i) {
        auto &e = entries[i];
        if (!exportUnderDir(e.file.path, base)) break;
        if (e.isDir) continue;
        if (target == QLatin1String("bundle")) {
            // mods 减法：整目录随包只包含启用的 .jar；.disabled 与其他文件仍不导出。
            if (exportModsArea(e.file.path) && !e.isMod) {
                e.selected = false;
                e.mode = QStringLiteral("exclude");
            } else {
                setExportFileMode(e, target);
            }
        } else if (target == QLatin1String("manifest")) {
            setExportFileMode(e, target);
        } else {
            setExportFileMode(e, QStringLiteral("exclude"));
        }
    }
    for (int i = index + 1; i < entries.size(); ++i) {
        auto &e = entries[i];
        if (!exportUnderDir(e.file.path, base)) break;
        if (!e.isDir || !exportDirIsLeaf(entries, i)) continue;
        e.selected = target == QLatin1String("bundle") && !exportModsArea(e.file.path);
        e.partial = false;
        e.mode = e.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
    }
    refreshExportDirs(entries, index);
}

bool exportAncestorsSafe(const QString &root, const QString &relative)
{
    QString current = root;
    const auto parts = relative.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (int i = 0; i + 1 < parts.size(); ++i) {
        current += QLatin1Char('/') + parts.at(i);
        const QFileInfo info(current);
        if (info.isSymLink() || !info.isDir()) return false;
    }
    return true;
}

} // namespace

void PackController::selectExport(int index, bool enabled)
{
    if (working || !validIndex(output, index)) return;
    auto &entry = output.entries[index];
    if (entry.isPatch) {
        if (entry.selected == enabled) return;
        setExportFileMode(entry, enabled ? QStringLiteral("bundle") : QStringLiteral("exclude"));
        scheduleExportChanged();
        return;
    }
    if (entry.isDir) {
        if (enabled) {
            if (entry.selected && !entry.partial) return;
            applyExportMode(output.entries, index, QStringLiteral("bundle"));
        } else {
            if (!entry.selected && !entry.partial) return;
            if (exportDirIsLeaf(output.entries, index)) {
                entry.selected = false;
                entry.partial = false;
                entry.mode = QStringLiteral("exclude");
            } else {
                // 解除勾选：已随包的启用 .jar 恢复「仅写清单」，普通文件不导出；显式排除保持排除。
                const QString base = entry.file.path;
                for (int i = index + 1; i < output.entries.size(); ++i) {
                    auto &e = output.entries[i];
                    if (!exportUnderDir(e.file.path, base)) break;
                    if (e.isDir || e.isPatch) continue;
                    if (e.selected || e.mode == QLatin1String("bundle"))
                        setExportFileMode(e, e.isMod ? QStringLiteral("manifest") : QStringLiteral("exclude"));
                }
                for (int i = index + 1; i < output.entries.size(); ++i) {
                    auto &e = output.entries[i];
                    if (!exportUnderDir(e.file.path, base)) break;
                    if (e.isDir && exportDirIsLeaf(output.entries, i) && e.selected) {
                        e.selected = false;
                        e.partial = false;
                        e.mode = QStringLiteral("exclude");
                    }
                }
                refreshExportDirs(output.entries, index);
            }
        }
        scheduleExportChanged();
        return;
    }
    if (enabled) {
        if (entry.selected || entry.mode == QLatin1String("bundle")) return;
        setExportFileMode(entry, QStringLiteral("bundle"));
    } else {
        if (!entry.selected && entry.mode != QLatin1String("bundle")) return;
        setExportFileMode(entry, entry.isMod ? QStringLiteral("manifest") : QStringLiteral("exclude"));
    }
    refreshExportDirs(output.entries, index);
    scheduleExportChanged();
}

void PackController::setExportMode(int index, const QString &mode)
{
    if (working || !validIndex(output, index)) return;
    const QString target = mode.trimmed().toLower();
    if (target != QLatin1String("bundle") && target != QLatin1String("manifest")
        && target != QLatin1String("exclude")) return;
    const auto before = output.entries[index].selected;
    const auto beforeMode = output.entries[index].mode;
    applyExportMode(output.entries, index, target);
    if (output.entries.at(index).selected != before || output.entries.at(index).mode != beforeMode
        || output.entries.at(index).isDir)
        scheduleExportChanged();
}

void PackController::selectAllExport(bool enabled)
{
    if (working) return;
    for (int i = 0; i < output.entries.size(); ++i) {
        auto &e = output.entries[i];
        if (e.isDir) continue;
        if (e.isPatch) {
            // 补丁需作者逐项确认可分发，全选不会自动打包；全不选时取消。
            if (!enabled) {
                e.selected = false;
                e.mode = QStringLiteral("exclude");
            }
            continue;
        }
        const bool underMods = e.file.path.startsWith(QLatin1String("mods/"));
        if (enabled) {
            if (underMods && !e.isMod) continue; // 模组减法：.disabled 与其他文件不随全选打包
            setExportFileMode(e, QStringLiteral("bundle"));
        } else if (e.selected || e.mode == QLatin1String("bundle")) {
            setExportFileMode(e, e.isMod ? QStringLiteral("manifest") : QStringLiteral("exclude"));
        }
    }
    for (int i = 0; i < output.entries.size(); ++i) {
        auto &e = output.entries[i];
        if (!e.isDir || !exportDirIsLeaf(output.entries, i)) continue;
        if (enabled) {
            if (exportModsArea(e.file.path)) continue; // mods 子树中的空目录不随全选打包
            e.selected = true;
            e.partial = false;
            e.mode = QStringLiteral("bundle");
        } else if (e.selected) {
            e.selected = false;
            e.partial = false;
            e.mode = QStringLiteral("exclude");
        }
    }
    for (int i = int(output.entries.size()) - 1; i >= 0; --i)
        if (output.entries.at(i).isDir) recomputeExportDir(output.entries, i);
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
    output.entries[index].error.clear();
    emit exportChanged();
}

bool PackController::identifyMods()
{
    if (!exportValid()) return false;
    run(i18n::message("packio.controller.identify.searching"), [data = output](const packs::Context &ctx) {
        Result r;
        r.data = data;
        int matched = 0, unknown = 0;
        for (int i = 0; i < r.data.entries.size() && !ctx.cancelled(); ++i) {
            auto &row = r.data.entries[i];
            // 识别只对「仅写清单」的模组启用：随包、排除、普通文件与补丁都不参与。
            if (!row.isMod || row.isDir || row.isPatch || row.mode != QLatin1String("manifest")) continue;
            if (!row.file.projectId.isEmpty() && !row.file.versionId.isEmpty()) continue;
            const auto path = data.root + "/" + row.file.path;
            if (ctx.progress) ctx.progress(i18n::text("packio.controller.identify.item").arg(row.file.path), i, r.data.entries.size());
            packs::File identified = row.file;
            if (exportAncestorsSafe(data.root, row.file.path) && !QFileInfo(path).isSymLink()
                && packs::identify(path, &identified, ctx, &row.error)) {
                identified.path = row.file.path;
                identified.title = row.file.title;
                identified.source.clear();
                identified.componentKind.clear();
                row.file = identified;
                ++matched;
            } else {
                ++unknown;
            }
        }
        r.keyedStatus = i18n::message("packio.controller.identify.summary", {matched, unknown});
        return r;
    }, [this](Result &r) {
        output = std::move(r.data);
        finished(r.keyedStatus.isEmpty() ? i18n::Message() : r.keyedStatus,
                 r.error.isEmpty() ? i18n::Message() : i18n::Message::raw(r.error));
        emit exportChanged();
    });
    return true;
}

bool PackController::exportPack(const QString &url, const QString &name, const QString &icon,
                                const QString &description, const QString &version)
{
    if (!exportValid()) return false;
    QString path = localPath(url);
    if (path.isEmpty()) return fail(i18n::message("packio.controller.export.outputRequired"));
    if (!path.endsWith(".7z", Qt::CaseInsensitive)) path += ".7z";
    auto &m = output.manifest;
    m.name = name.trimmed();
    m.icon = icon.trimmed();
    m.description = description;
    m.version = version.trimmed();
    run(i18n::message("packio.controller.export.compressing"), [data = output, path](const packs::Context &ctx) {
        Result r;
        if (!packs::exportSelected(data, path, ctx, &r.error) && r.error.isEmpty())
            r.keyedError = i18n::message("packio.controller.export.failed");
        return r;
    }, [this, path](Result &r) {
        const i18n::Message error = !r.error.isEmpty() ? i18n::Message::raw(r.error) : r.keyedError;
        finished(error.isEmpty() ? i18n::message("packio.controller.export.exported", {path})
                                 : i18n::Message(),
                 error);
        if (error.isEmpty()) emit exported(path);
    });
    return true;
}