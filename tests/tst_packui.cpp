// 整合包界面自动化测试：用假 PackController（与 src/packcontroller.h 契约一致）驱动
// qml/dialogs/PackImportPane.qml 与 qml/dialogs/PackExportWindow.qml，验证预览、选择、缺件补齐、
// 进度/取消/重试、导出编辑、ID 校验、模组识别以及共享任务等待与窗口关闭取消。
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QScopedPointer>
#include <QSet>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QWindow>

namespace {

QString harnessPath()
{
    const QString found = QFINDTESTDATA("packui_harness.qml");
    if (!found.isEmpty() && QFileInfo::exists(found))
        return QFileInfo(found).absoluteFilePath();
    const QStringList candidates{
        QDir::current().absoluteFilePath("tests/packui_harness.qml"),
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("../tests/packui_harness.qml"),
    };
    for (const auto &candidate : candidates) {
        if (QFileInfo::exists(candidate))
            return QFileInfo(candidate).canonicalFilePath();
    }
    return {};
}

QString exportQmlPath()
{
    const QString harness = harnessPath();
    if (harness.isEmpty())
        return {};
    return QFileInfo(QDir(QFileInfo(harness).absolutePath()).absoluteFilePath("../qml/dialogs/PackExportWindow.qml"))
        .canonicalFilePath();
}

// 同时遍历 QObject 子树与 QQuickItem 可视子项：ListView 委托可能不在 QObject 子树里。
void collectDeep(QObject *object, QList<QObject *> &out, QSet<QObject *> &seen)
{
    if (!object || seen.contains(object))
        return;
    seen.insert(object);
    out << object;
    if (auto *item = qobject_cast<QQuickItem *>(object)) {
        for (QQuickItem *child : item->childItems())
            collectDeep(child, out, seen);
    }
    for (QObject *child : object->children())
        collectDeep(child, out, seen);
}

QList<QObject *> deepObjects(QObject *root)
{
    QList<QObject *> out;
    QSet<QObject *> seen;
    collectDeep(root, out, seen);
    return out;
}

bool isAttached(QObject *object)
{
    auto *item = qobject_cast<QQuickItem *>(object);
    return !item || item->window() != nullptr;
}

QObject *findDeep(QObject *root, const QString &name)
{
    QObject *fallback = nullptr;
    for (auto *object : deepObjects(root)) {
        if (object->objectName() != name)
            continue;
        if (isAttached(object))
            return object;
        if (!fallback)
            fallback = object;
    }
    return fallback;
}

QString textOf(QObject *root, const char *name)
{
    QObject *label = findDeep(root, name);
    return label ? label->property("text").toString() : QString("<missing ") + name + ">";
}

bool visibleOf(QObject *root, const char *name)
{
    QObject *object = findDeep(root, name);
    return object && object->property("visible").toBool();
}

// 生效可见性（考虑父项隐藏）：用于断言「补齐文件…」按钮不会出现在远程缺件行里。
bool shownOf(QObject *root, const char *name)
{
    QObject *object = findDeep(root, name);
    auto *item = qobject_cast<QQuickItem *>(object);
    return item && item->isVisible();
}

bool enabledOf(QObject *root, const char *name)
{
    QObject *object = findDeep(root, name);
    return object && object->property("enabled").toBool();
}

// 逐个字符向窗口发送按键，模拟用户在聚焦的 TextField 中输入。
void typeText(QWindow *window, const QString &text)
{
    for (const QChar &ch : text) {
        QTest::keyClick(window, char(ch.toLatin1()));
        QTest::qWait(8);
    }
}

// 读取 list<string> 属性（FileDialog.nameFilters 等），兼容 QStringList 与 QVariantList 两种存储。
QStringList stringListOf(QObject *object, const char *name)
{
    const QVariant value = object ? object->property(name) : QVariant();
    if (value.metaType().id() == QMetaType::QStringList)
        return value.toStringList();
    QStringList out;
    for (const QVariant &item : value.toList())
        out << item.toString();
    return out;
}

// 用 QQC2 的 click() 槽触发按钮：既发出 clicked 信号，也完成复选切换；禁用时不触发。
bool click(QObject *object)
{
    return object && QMetaObject::invokeMethod(object, "click");
}

void clickCheck(QObject *object, bool checked)
{
    if (!object)
        return;
    if (object->property("checked").toBool() != checked)
        QMetaObject::invokeMethod(object, "click");
}

bool invokeVariant(QObject *object, const char *method, const QVariant &arg)
{
    return object && QMetaObject::invokeMethod(object, method, Q_ARG(QVariant, arg));
}

bool invokeTwoVariants(QObject *object, const char *method, const QVariant &first, const QVariant &second)
{
    return object && QMetaObject::invokeMethod(object, method, Q_ARG(QVariant, first), Q_ARG(QVariant, second));
}

// 读取三态复选框的 checkState（Qt.Unchecked=0 / Qt.PartiallyChecked=1 / Qt.Checked=2）；找不到返回 -1。
int checkStateOf(QObject *root, const char *name)
{
    QObject *object = findDeep(root, name);
    return object ? object->property("checkState").toInt() : -1;
}

// 触发 QQC2.ComboBox 的 activated(index) 信号，等价于用户在下拉列表中选定一项。
bool activateCombo(QObject *combo, int index)
{
    return combo && QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, index));
}

// 控件左上角在窗口场景中的 x：用于断言层级缩进（子项比父项靠右）。
double sceneXOf(QObject *root, const char *name)
{
    auto *item = qobject_cast<QQuickItem *>(findDeep(root, name));
    return item ? item->mapToScene(QPointF(0, 0)).x() : -1.0;
}

// 与 PackController 公开契约一致的假控制器。所有异步操作先进入 busy，由测试显式“完成”以验证
// 进度、取消、失败与重试；状态变更顺序尽量贴近真实控制器（finished 先发 busyChanged，再发数据信号）。
class FakePacks : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString status READ status NOTIFY progressChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QVariantMap preview READ preview NOTIFY previewChanged)
    Q_PROPERTY(QVariantList entries READ entries NOTIFY previewChanged)
    Q_PROPERTY(QVariantMap exportInfo READ exportInfo NOTIFY exportChanged)
    Q_PROPERTY(QVariantList exportItems READ exportItems NOTIFY exportChanged)
public:
    struct Entry {
        int index = -1;
        QString path, title, platform, projectId, versionId, error, replacement;
        // 导出树字段（与 src/packworkflow.h Selection 约定一致）：depth 顶层 0；mode 为 bundle/manifest/exclude；
        // isDir/partial/isPatch 与 path 一起用于层级缩进、三态勾选与补丁分发确认。
        QString mode;
        int depth = 0;
        bool required = true;
        bool selected = false;
        bool local = false;
        bool missing = false;
        bool isMod = false;
        bool isDir = false;
        bool partial = false;
        bool isPatch = false;
        qint64 size = -1;

        QVariantMap map() const
        {
            return QVariantMap{
                {"index", index}, {"path", path}, {"title", title}, {"platform", platform},
                {"projectId", projectId}, {"versionId", versionId}, {"required", required},
                {"selected", selected}, {"local", local}, {"isMod", isMod}, {"missing", missing},
                {"error", error}, {"replacement", replacement}, {"size", size},
                {"depth", depth}, {"isDir", isDir}, {"partial", partial}, {"mode", mode},
                {"isPatch", isPatch},
            };
        }
    };
    struct ModIdsCall {
        int index = -1;
        QString platform, projectId, versionId;
    };

    bool busy() const { return m_busy; }
    QString status() const { return m_status; }
    QString error() const { return m_error; }
    double progress() const { return m_progress; }
    QVariantMap preview() const { return m_preview; }
    QVariantList entries() const { return maps(m_entries); }
    QVariantMap exportInfo() const { return m_exportInfo; }
    QVariantList exportItems() const { return maps(m_exportItems); }

    void reindex()
    {
        for (int i = 0; i < m_entries.size(); ++i)
            m_entries[i].index = i;
        for (int i = 0; i < m_exportItems.size(); ++i)
            m_exportItems[i].index = i;
    }

    Q_INVOKABLE bool inspectSource(const QString &source)
    {
        inspectCalls << source;
        if (m_busy)
            return false;
        m_preview.clear();
        m_entries.clear();
        m_status = QStringLiteral("读取整合包…");
        m_error.clear();
        m_progress = -1;
        emit previewChanged();
        emit errorChanged();
        emit progressChanged();
        m_busy = true;
        emit busyChanged();
        return true;
    }

    Q_INVOKABLE void setSelected(int index, bool enabled)
    {
        ++setSelectedCalls;
        lastSetSelectedIndex = index;
        lastSetSelectedEnabled = enabled;
        if (m_busy || index < 0 || index >= m_entries.size())
            return;
        auto &entry = m_entries[index];
        // 与真实 PackController::setSelected 一致：只锁「必需且来自远程」（source 为空，local=false）的条目；
        // 来自包内的条目（local=true，如存档、配置）均可取消选择。
        if (!entry.local && entry.required && !enabled)
            return;
        if (entry.selected == enabled)
            return;
        entry.selected = enabled;
        if (!enabled)
            entry.error.clear();
        emit previewChanged();
    }

    Q_INVOKABLE void replaceFile(int index, const QString &url)
    {
        ++replaceCalls;
        lastReplaceIndex = index;
        lastReplaceUrl = url;
        if (m_busy || index < 0 || index >= m_entries.size())
            return;
        auto &entry = m_entries[index];
        // 与真实 PackController::replaceFile 一致：只处理 source 为空的远程条目（local=false）；
        // 包内条目（local=true）直接忽略。
        if (entry.local)
            return;
        if (rejectReplace) {
            // 模拟控制器拒绝不可读取的本地文件：fail() 置 error 并返回，条目不改变。
            m_error = QStringLiteral("请选择可读取的本地文件。");
            emit errorChanged();
            return;
        }
        const QUrl parsed(url);
        entry.replacement = parsed.isLocalFile() ? parsed.toLocalFile() : url;
        entry.selected = true;
        entry.error.clear();
        entry.missing = false;
        emit previewChanged();
    }

    Q_INVOKABLE bool importPack(const QString &name, const QString &group, const QString &icon)
    {
        ++importCalls;
        lastImportName = name;
        lastImportGroup = group;
        lastImportIcon = icon;
        if (m_busy)
            return false;
        if (m_preview.isEmpty()) {
            m_error = QStringLiteral("请先读取整合包。");
            emit errorChanged();
            return false;
        }
        m_busy = true;
        m_error.clear();
        m_status = QStringLiteral("准备新实例…");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        return true;
    }

    Q_INVOKABLE bool prepareExport(const QString &id)
    {
        prepareCalls << id;
        if (m_busy)
            return false;
        m_exportInfo.clear();
        m_exportItems.clear();
        emit exportChanged();
        m_busy = true;
        m_error.clear();
        m_status = QStringLiteral("读取实例目录…");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        return true;
    }

    // 与 src/packcontroller.cpp 的 selectExport 一致：
    //  - 单个 JAR 勾选=随包；取消勾选恢复「仅写清单」；普通文件/补丁勾选=随包，取消=排除；
    //  - 目录递归：勾选=目录内可随包项随包（mods 子树只含启用的 .jar，.disabled/其他文件仍不导出）；
    //    解除勾选只把已随包项恢复为仅写清单（JAR）或排除，显式排除保持排除；
    //  - 补丁只由作者逐项确认，不在任何目录递归范围内。
    Q_INVOKABLE void selectExport(int index, bool enabled)
    {
        ++selectExportCalls;
        lastSelectExportIndex = index;
        lastSelectExportEnabled = enabled;
        if (m_busy || index < 0 || index >= m_exportItems.size())
            return;
        auto &entry = m_exportItems[index];
        if (entry.isPatch) {
            if (entry.selected == enabled)
                return;
            setFileMode(entry, enabled ? QStringLiteral("bundle") : QStringLiteral("exclude"));
            emit exportChanged();
            return;
        }
        if (entry.isDir) {
            if (enabled) {
                if (entry.selected && !entry.partial)
                    return;
                applyExportMode(index, QStringLiteral("bundle"));
            } else {
                if (!entry.selected && !entry.partial)
                    return;
                if (dirIsLeaf(m_exportItems, index)) {
                    entry.selected = false;
                    entry.partial = false;
                    entry.mode = QStringLiteral("exclude");
                } else {
                    const QString base = entry.path;
                    for (int i = index + 1; i < m_exportItems.size(); ++i) {
                        auto &e = m_exportItems[i];
                        if (!exportsUnder(e.path, base))
                            break;
                        if (e.isDir || e.isPatch)
                            continue;
                        if (e.selected || e.mode == QLatin1String("bundle"))
                            setFileMode(e, e.isMod ? QStringLiteral("manifest") : QStringLiteral("exclude"));
                    }
                    for (int i = index + 1; i < m_exportItems.size(); ++i) {
                        auto &e = m_exportItems[i];
                        if (!exportsUnder(e.path, base))
                            break;
                        if (e.isDir && dirIsLeaf(m_exportItems, i) && e.selected) {
                            e.selected = false;
                            e.partial = false;
                            e.mode = QStringLiteral("exclude");
                        }
                    }
                    refreshDirs(index);
                }
            }
            emit exportChanged();
            return;
        }
        if (enabled) {
            if (entry.selected || entry.mode == QLatin1String("bundle"))
                return;
            setFileMode(entry, QStringLiteral("bundle"));
        } else {
            if (!entry.selected && entry.mode != QLatin1String("bundle"))
                return;
            setFileMode(entry, entry.isMod ? QStringLiteral("manifest") : QStringLiteral("exclude"));
        }
        refreshDirs(index);
        emit exportChanged();
    }

    // 模组显式状态：随包 / 仅写清单 / 排除；目录递归（bundle 全部随包，manifest 只恢复清单，exclude 明确排除）。
    Q_INVOKABLE void setExportMode(int index, const QString &mode)
    {
        ++setExportModeCalls;
        lastSetExportModeIndex = index;
        lastSetExportModeMode = mode;
        if (m_busy || index < 0 || index >= m_exportItems.size())
            return;
        const QString clean = mode.trimmed().toLower();
        if (clean != QLatin1String("bundle") && clean != QLatin1String("manifest") && clean != QLatin1String("exclude"))
            return;
        applyExportMode(index, clean);
        emit exportChanged();
    }

    // 与 src/packcontroller.cpp 的 selectAllExport 一致：
    //  - 全选：普通文件与目录内可随包项随包；mods 子树只打包启用的 .jar（.disabled/其他文件与
    //    mods 下空目录不随全选）；补丁不会自动打包；
    //  - 全不选：已随包/已确认的项（含补丁）取消，JAR 回到仅写清单、普通文件排除；显式排除保持排除。
    Q_INVOKABLE void selectAllExport(bool enabled)
    {
        ++selectAllExportCalls;
        lastSelectAllEnabled = enabled;
        if (m_busy)
            return;
        for (int i = 0; i < m_exportItems.size(); ++i) {
            auto &e = m_exportItems[i];
            if (e.isDir)
                continue;
            if (e.isPatch) {
                if (!enabled) {
                    e.selected = false;
                    e.mode = QStringLiteral("exclude");
                }
                continue;
            }
            const bool underMods = e.path.startsWith(QLatin1String("mods/"));
            if (enabled) {
                if (underMods && !e.isMod)
                    continue;
                setFileMode(e, QStringLiteral("bundle"));
            } else if (e.selected || e.mode == QLatin1String("bundle")) {
                setFileMode(e, e.isMod ? QStringLiteral("manifest") : QStringLiteral("exclude"));
            }
        }
        for (int i = 0; i < m_exportItems.size(); ++i) {
            auto &e = m_exportItems[i];
            if (!e.isDir || !dirIsLeaf(m_exportItems, i))
                continue;
            if (enabled) {
                if (exportModsArea(e.path))
                    continue;
                e.selected = true;
                e.partial = false;
                e.mode = QStringLiteral("bundle");
            } else if (e.selected) {
                e.selected = false;
                e.partial = false;
                e.mode = QStringLiteral("exclude");
            }
        }
        for (int i = m_exportItems.size() - 1; i >= 0; --i)
            if (m_exportItems[i].isDir && !dirIsLeaf(m_exportItems, i))
                recomputeDir(i);
        emit exportChanged();
    }

    Q_INVOKABLE void setModIds(int index, const QString &platform, const QString &projectId, const QString &versionId)
    {
        const auto cleanPlatform = platform.trimmed().toLower();
        modIdCalls.append({index, cleanPlatform, projectId.trimmed(), versionId.trimmed()});
        if (m_busy || index < 0 || index >= m_exportItems.size() || !m_exportItems[index].isMod)
            return;
        auto &entry = m_exportItems[index];
        if (entry.platform == cleanPlatform && entry.projectId == projectId.trimmed()
            && entry.versionId == versionId.trimmed())
            return;
        entry.platform = cleanPlatform;
        entry.projectId = projectId.trimmed();
        entry.versionId = versionId.trimmed();
        emit exportChanged();
    }

    Q_INVOKABLE bool identifyMods()
    {
        ++identifyCalls;
        if (m_busy)
            return false;
        m_busy = true;
        m_error.clear();
        m_status = QStringLiteral("按文件指纹查找模组…");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        return true;
    }

    Q_INVOKABLE bool exportPack(const QString &outputUrl, const QString &name, const QString &icon,
                                const QString &description, const QString &version)
    {
        ++exportCalls;
        lastExportUrl = outputUrl;
        lastExportName = name;
        lastExportIcon = icon;
        lastExportDescription = description;
        lastExportVersion = version;
        if (m_busy)
            return false;
        m_busy = true;
        m_error.clear();
        m_status = QStringLiteral("正在压缩整合包…");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        return true;
    }

    Q_INVOKABLE void cancel()
    {
        ++cancelCalls;
    }

    Q_INVOKABLE void reset()
    {
        if (m_busy)
            return;
        ++resetCalls;
        m_preview.clear();
        m_entries.clear();
        m_status.clear();
        m_error.clear();
        m_progress = -1;
        emit previewChanged();
        emit errorChanged();
        emit progressChanged();
    }

public slots:
    void noteSuggested(const QString &name, const QString &icon)
    {
        ++suggestedCount;
        suggestedName = name;
        suggestedIcon = icon;
    }
    void noteCompleted() { ++completedCount; }

public:
    // ---- 测试驱动：完成各个异步任务 ----
    void finishInspect()
    {
        m_busy = false;
        m_error.clear();
        m_status.clear();
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        emit previewChanged();
    }

    void finishImportSuccess(const QString &id)
    {
        m_preview.clear();
        m_entries.clear();
        m_busy = false;
        m_error.clear();
        m_status = QStringLiteral("已导入 新实例");
        m_progress = 1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        emit previewChanged();
        emit imported(id);
    }

    void finishImportFailure(const QString &message, const QList<Entry> &entries = QList<Entry>())
    {
        if (!entries.isEmpty()) {
            m_entries = entries;
            reindex();
        }
        m_busy = false;
        m_error = message;
        m_status.clear();
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        emit previewChanged();
    }

    void finishImportCancelled()
    {
        m_busy = false;
        m_status = QStringLiteral("任务已取消");
        m_error = QStringLiteral("已取消，原始文件未改变。");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
    }

    void finishPrepare()
    {
        m_busy = false;
        m_error.clear();
        m_status.clear();
        m_progress = 1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        emit exportChanged();
    }

    void finishIdentify(const QString &message, const QList<Entry> &items)
    {
        m_exportItems = items;
        reindex();
        m_busy = false;
        m_error.clear();
        m_status = message;
        m_progress = 1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        emit exportChanged();
    }

    void finishIdentifyCancelled()
    {
        m_busy = false;
        m_status = QStringLiteral("任务已取消");
        m_error = QStringLiteral("已取消，原始文件未改变。");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
    }

    void finishExport(const QString &path)
    {
        m_busy = false;
        m_error.clear();
        m_status = QStringLiteral("已导出 %1").arg(path);
        m_progress = 1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
        emit exported(path);
    }

    void finishExportFailure(const QString &message)
    {
        m_busy = false;
        m_error = message;
        m_status.clear();
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
    }

    void finishExportCancelled()
    {
        m_busy = false;
        m_status = QStringLiteral("任务已取消");
        m_error = QStringLiteral("已取消，原始文件未改变。");
        m_progress = -1;
        emit errorChanged();
        emit progressChanged();
        emit busyChanged();
    }

    // 模拟另一个窗口正在进行的整合包任务。
    void externalBusy(bool value, const QString &message = QString())
    {
        m_busy = value;
        if (!message.isEmpty()) {
            m_status = message;
            emit progressChanged();
        }
        emit busyChanged();
    }

    // 模拟 replaceFile 被控制器拒绝（不可读取的本地文件）；下一次成功替换前保持为真。
    bool rejectReplace = false;

    // 公开给测试的观察与数据。
    QVariantMap m_preview;
    QList<Entry> m_entries;
    QVariantMap m_exportInfo;
    QList<Entry> m_exportItems;

    QStringList inspectCalls;
    int resetCalls = 0;
    int cancelCalls = 0;
    int importCalls = 0;
    int identifyCalls = 0;
    int exportCalls = 0;
    int setSelectedCalls = 0;
    int lastSetSelectedIndex = -1;
    bool lastSetSelectedEnabled = false;
    int replaceCalls = 0;
    int lastReplaceIndex = -1;
    QString lastReplaceUrl;
    int selectExportCalls = 0;
    int lastSelectExportIndex = -1;
    bool lastSelectExportEnabled = false;
    int setExportModeCalls = 0;
    int lastSetExportModeIndex = -1;
    QString lastSetExportModeMode;
    int selectAllExportCalls = 0;
    bool lastSelectAllEnabled = false;
    QList<ModIdsCall> modIdCalls;
    QStringList prepareCalls;
    QString lastImportName, lastImportGroup, lastImportIcon;
    QString lastExportUrl, lastExportName, lastExportIcon, lastExportDescription, lastExportVersion;
    int suggestedCount = 0;
    QString suggestedName, suggestedIcon;
    int completedCount = 0;

signals:
    void busyChanged();
    void progressChanged();
    void errorChanged();
    void previewChanged();
    void exportChanged();
    void imported(const QString &id);
    void exported(const QString &path);

private:
    static QVariantList maps(const QList<Entry> &list)
    {
        QVariantList result;
        result.reserve(list.size());
        for (const auto &entry : list)
            result.append(entry.map());
        return result;
    }

    static bool exportsUnder(const QString &path, const QString &dir)
    {
        return path.startsWith(dir + QLatin1Char('/'));
    }
    static bool exportModsArea(const QString &path)
    {
        return path == QLatin1String("mods") || path.startsWith(QLatin1String("mods/"));
    }
    static bool dirIsLeaf(const QList<Entry> &entries, int index)
    {
        return index + 1 >= entries.size() || !exportsUnder(entries.at(index + 1).path, entries.at(index).path);
    }
    static void setFileMode(Entry &entry, const QString &mode)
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

    // 以下目录汇总/刷新/递归规则与 src/packcontroller.cpp 的 recomputeExportDir / refreshExportDirs /
    // applyExportMode 一致：mods 子树只统计启用的 .jar（.disabled 与其他普通文件不参与半选/全选）；
    // 目录解除勾选时只把已随包项恢复为「仅写清单」或排除，显式排除保持不变。
    void recomputeDir(int index)
    {
        auto &dir = m_exportItems[index];
        const QString base = dir.path;
        if (dirIsLeaf(m_exportItems, index)) {
            dir.partial = false;
            dir.mode = dir.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
            return;
        }
        if (exportModsArea(base)) {
            bool any = false, all = true, anyBundle = false, anyManifest = false;
            for (int i = index + 1; i < m_exportItems.size(); ++i) {
                const auto &e = m_exportItems.at(i);
                if (!exportsUnder(e.path, base))
                    break;
                if (e.isDir || e.isPatch || !e.isMod)
                    continue;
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
        for (int i = index + 1; i < m_exportItems.size(); ++i) {
            const auto &e = m_exportItems.at(i);
            if (!exportsUnder(e.path, base))
                break;
            bool bundle = false;
            if (e.isDir) {
                bundle = e.selected && !e.partial;
                if (e.selected || e.partial)
                    any = true;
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

    void refreshDirs(int index)
    {
        const QString path = m_exportItems.at(index).path;
        if (m_exportItems.at(index).isDir) {
            for (int i = int(m_exportItems.size()) - 1; i > index; --i)
                if (m_exportItems.at(i).isDir && exportsUnder(m_exportItems.at(i).path, path))
                    recomputeDir(i);
            recomputeDir(index);
        }
        for (int i = index - 1; i >= 0; --i)
            if (m_exportItems.at(i).isDir && exportsUnder(path, m_exportItems.at(i).path))
                recomputeDir(i);
    }

    void applyExportMode(int index, const QString &mode)
    {
        auto &root = m_exportItems[index];
        if (root.isPatch || !root.isDir) {
            setFileMode(root, mode);
            refreshDirs(index);
            return;
        }
        const QString base = root.path;
        if (dirIsLeaf(m_exportItems, index)) {
            root.selected = mode == QLatin1String("bundle");
            root.partial = false;
            root.mode = root.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
            refreshDirs(index);
            return;
        }
        for (int i = index + 1; i < m_exportItems.size(); ++i) {
            auto &e = m_exportItems[i];
            if (!exportsUnder(e.path, base))
                break;
            if (e.isDir)
                continue;
            if (mode == QLatin1String("bundle")) {
                // mods 减法：整目录随包只包含启用的 .jar；.disabled 与其他文件仍不导出。
                if (exportModsArea(e.path) && !e.isMod) {
                    e.selected = false;
                    e.mode = QStringLiteral("exclude");
                } else {
                    setFileMode(e, mode);
                }
            } else if (mode == QLatin1String("manifest")) {
                setFileMode(e, mode);
            } else {
                setFileMode(e, QStringLiteral("exclude"));
            }
        }
        for (int i = index + 1; i < m_exportItems.size(); ++i) {
            auto &e = m_exportItems[i];
            if (!exportsUnder(e.path, base))
                break;
            if (!e.isDir || !dirIsLeaf(m_exportItems, i))
                continue;
            e.selected = mode == QLatin1String("bundle") && !exportModsArea(e.path);
            e.partial = false;
            e.mode = e.selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
        }
        refreshDirs(index);
    }
    bool m_busy = false;
    QString m_status, m_error;
    double m_progress = -1;
};

FakePacks::Entry importEntry(const QString &path, const QString &title, bool required, bool selected,
                             bool local, qint64 size = -1)
{
    FakePacks::Entry entry;
    entry.path = path;
    entry.title = title;
    entry.required = required;
    entry.selected = selected;
    entry.local = local;
    entry.size = size;
    return entry;
}

FakePacks::Entry exportDir(const QString &path, bool selected)
{
    FakePacks::Entry entry;
    entry.path = path;
    entry.title = path;
    entry.selected = selected;
    entry.isMod = false;
    entry.isDir = true;
    entry.mode = selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
    return entry;
}

FakePacks::Entry exportMod(const QString &fileName, bool selected, const QString &platform = {},
                           const QString &projectId = {}, const QString &versionId = {})
{
    FakePacks::Entry entry;
    entry.path = QStringLiteral("mods/") + fileName;
    entry.title = fileName;
    entry.selected = selected;
    entry.isMod = true;
    entry.platform = platform;
    entry.projectId = projectId;
    entry.versionId = versionId;
    entry.mode = selected ? QStringLiteral("bundle") : QStringLiteral("manifest");
    return entry;
}

// ---- 导出树测试数据（扁平先序）：depth 顶层 0；mode 为 bundle/manifest/exclude。 ----
FakePacks::Entry treeDir(const QString &path, int depth, bool selected, bool partial = false)
{
    FakePacks::Entry entry;
    entry.path = path;
    entry.title = path.mid(path.lastIndexOf('/') + 1);
    entry.depth = depth;
    entry.isDir = true;
    entry.selected = selected;
    entry.partial = partial;
    entry.mode = selected ? QStringLiteral("bundle")
                          : (partial ? QStringLiteral("manifest") : QStringLiteral("exclude"));
    return entry;
}

FakePacks::Entry treeFile(const QString &path, int depth, bool selected)
{
    FakePacks::Entry entry;
    entry.path = path;
    entry.title = path.mid(path.lastIndexOf('/') + 1);
    entry.depth = depth;
    entry.selected = selected;
    entry.mode = selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
    return entry;
}

FakePacks::Entry treeMod(const QString &path, int depth, const QString &mode,
                         const QString &platform = {}, const QString &projectId = {},
                         const QString &versionId = {})
{
    FakePacks::Entry entry;
    entry.path = path;
    entry.title = path.mid(path.lastIndexOf('/') + 1);
    entry.depth = depth;
    entry.isMod = true;
    entry.selected = mode == QStringLiteral("bundle");
    entry.mode = mode;
    entry.platform = platform;
    entry.projectId = projectId;
    entry.versionId = versionId;
    return entry;
}

// 补丁是独立顶部行：真实控制器给出 .lqj-patches/<hash>.jar 的 path 与纯文件名 title。
FakePacks::Entry treePatch(const QString &title, const QString &hash, bool selected = false)
{
    FakePacks::Entry entry;
    entry.path = QStringLiteral(".lqj-patches/") + hash + QStringLiteral(".jar");
    entry.title = title;
    entry.depth = 0;
    entry.isPatch = true;
    entry.selected = selected;
    entry.mode = selected ? QStringLiteral("bundle") : QStringLiteral("exclude");
    return entry;
}

QVariantMap adventurePreview()
{
    return QVariantMap{
        {"format", "LQJ"}, {"name", "冒险整合包"}, {"icon", "package-x-generic"},
        {"version", "1.2.0"}, {"description", "测试描述：适合小窗预览"},
        {"minecraft", "1.20.1"}, {"loader", "fabric"}, {"loaderVersion", "0.15.11"},
        {"warnings", QVariantList{QStringLiteral("缺少可选文件")}},
    };
}

QList<FakePacks::Entry> adventureEntries()
{
    auto config = importEntry("config", "config", true, true, true, 1234);
    auto remote = importEntry("mods/example.jar", "Example Mod", true, true, false, 2048);
    remote.platform = "modrinth";
    remote.projectId = "proj1";
    remote.versionId = "ver1";
    return {config, remote};
}

QVariantMap exportInfoMap(const QString &id = QStringLiteral("inst-1"))
{
    return QVariantMap{
        {"format", "LQJ"}, {"name", "测试实例"}, {"icon", "package-x-generic"},
        {"version", "2.0.0"}, {"description", "原描述"}, {"minecraft", "1.20.1"},
        {"loader", "fabric"}, {"loaderVersion", "0.15.11"}, {"instanceId", id},
    };
}

class PackUiTests : public QObject {
    Q_OBJECT
private slots:
    void importPreviewSelectionAndComplete();
    void importCancelFailureRepairRetry();
    void importPreviewKeepsAuthorContentLiteral();
    void exportPrepareEditAndExport();
    void exportKeepsAuthorDescriptionLiteral();
    void exportIdentifyGuardsCancelRetry();
    void exportKeepsManualIdsAcrossRefresh();
    void exportWindowsKeepOwnTasks();
    void exportWaitsForOtherTaskAndReload();
    void exportTreeHierarchyTriStateAndFilter();
    void exportModModesPatchesAndBatch();
    void exportTreeCompactLayout();
    void compactSmallWindowLayouts();
};

struct PaneEnv {
    FakePacks fake;
    QQmlApplicationEngine engine;
    QObject *root = nullptr;
    QObject *pane = nullptr;

    bool load()
    {
        engine.rootContext()->setContextProperty(QStringLiteral("packs"), &fake);
        engine.load(QUrl::fromLocalFile(harnessPath()));
        if (engine.rootObjects().isEmpty())
            return false;
        root = engine.rootObjects().constFirst();
        root->setProperty("width", 1000);
        root->setProperty("height", 960);
        root->setProperty("paneSource", QStringLiteral("../qml/dialogs/PackImportPane.qml"));
        for (int i = 0; i < 150 && !pane; ++i) {
            QTest::qWait(20);
            pane = findDeep(root, "packImportPane");
        }
        return pane != nullptr;
    }
};

struct ExportEnv {
    FakePacks fake;
    QQmlApplicationEngine engine;
    QScopedPointer<QObject> win;
    QScopedPointer<QObject> win2;

    bool createInto(QScopedPointer<QObject> &slot, const QString &instanceId)
    {
        engine.rootContext()->setContextProperty(QStringLiteral("packs"), &fake);
        QQmlComponent component(&engine, QUrl::fromLocalFile(exportQmlPath()));
        if (component.isError()) {
            qWarning().noquote() << "PackExportWindow load error:" << component.errorString();
            return false;
        }
        slot.reset(component.createWithInitialProperties({{QStringLiteral("instanceId"), instanceId}}));
        if (!slot) {
            qWarning().noquote() << "PackExportWindow create error:" << component.errorString();
            return false;
        }
        slot->setProperty("width", 900);
        slot->setProperty("height", 1200);
        return true;
    }

    bool create(const QString &instanceId = QStringLiteral("inst-1"))
    {
        return createInto(win, instanceId);
    }

    // 同一共享控制器下的第二个导出窗口（模拟两个实例管理/导出窗口同时打开）。
    bool createSecond(const QString &instanceId = QStringLiteral("inst-1"))
    {
        return createInto(win2, instanceId);
    }

    void show()
    {
        QMetaObject::invokeMethod(win.data(), "show");
        QTest::qWait(30);
    }

    void showSecond()
    {
        QMetaObject::invokeMethod(win2.data(), "show");
        QTest::qWait(30);
    }

    ~ExportEnv()
    {
        win2.reset();
        win.reset();
        QCoreApplication::processEvents();
    }
};

void PackUiTests::importPreviewSelectionAndComplete()
{
    PaneEnv env;
    env.fake.externalBusy(true, QStringLiteral("读取整合包…"));
    QVERIFY2(env.load(), "PackImportPane 未加载");
    // 控制器正忙（其他窗口任务）：不 reset、不抢占；空闲后再清理旧状态。
    QCOMPARE(env.fake.resetCalls, 0);
    QVERIFY(visibleOf(env.root, "packOtherTaskHint"));
    QVERIFY(!enabledOf(env.root, "packInspectButton"));
    env.fake.externalBusy(false);
    QTRY_COMPARE(env.fake.resetCalls, 1);
    QTRY_VERIFY(enabledOf(env.root, "packInspectButton"));
    QVERIFY(visibleOf(env.root, "packEmptyHint"));
    QVERIFY(!visibleOf(env.root, "packPreviewCard"));
    QVERIFY(!enabledOf(env.root, "packImportButton"));

    QObject *pane = env.pane;
    pane->setProperty("groupName", QStringLiteral("生存"));
    QObject::connect(pane, SIGNAL(suggested(QString,QString)), &env.fake, SLOT(noteSuggested(QString,QString)));
    QObject::connect(pane, SIGNAL(completed()), &env.fake, SLOT(noteCompleted()));

    // 空来源：只在本地提示，不调用控制器。
    QVERIFY(click(findDeep(env.root, "packInspectButton")));
    QCOMPARE(env.fake.inspectCalls.size(), 0);
    QVERIFY2(textOf(env.root, "packStatusText").contains(QStringLiteral("请先选择整合包")),
             qPrintable(textOf(env.root, "packStatusText")));

    // 填路径并检查：进入 busy，显示不确定进度条与取消按钮，禁用输入。
    findDeep(env.root, "packSourceField")->setProperty("text", QStringLiteral("/tmp/adventure.7z"));
    QVERIFY(click(findDeep(env.root, "packInspectButton")));
    QCOMPARE(env.fake.inspectCalls.size(), 1);
    QCOMPARE(env.fake.inspectCalls.first(), QString("/tmp/adventure.7z"));
    QVERIFY(env.fake.busy());
    QTRY_VERIFY(visibleOf(env.root, "packProgressBar"));
    QVERIFY(findDeep(env.root, "packProgressBar")->property("indeterminate").toBool());
    QVERIFY(!enabledOf(env.root, "packInspectButton"));
    QVERIFY(!enabledOf(env.root, "packSourceField"));
    QVERIFY(!enabledOf(env.root, "packImportButton"));
    QVERIFY(visibleOf(env.root, "packCancelButton"));
    QVERIFY(textOf(env.root, "packStatusText").contains(QStringLiteral("读取整合包")));

    // 读取完成：预览摘要、建议回填、条目状态与缺件提示。
    env.fake.m_preview = adventurePreview();
    QList<FakePacks::Entry> entries = adventureEntries();
    // 真实语义下的远程缺件：local=false（source 为空），required=true 必须选中；
    // 缺 CurseForge API Key 时无法自动取得，必须能在列表里手选本地文件补齐。
    auto cfMissing = importEntry("mods/cf-missing.jar", "CurseForge 缺件", true, true, false, 2048);
    cfMissing.platform = "curseforge";
    cfMissing.projectId = "123456";
    cfMissing.versionId = "7890123";
    cfMissing.missing = true;
    cfMissing.error = QStringLiteral("缺少 CurseForge API Key（CURSEFORGE_API_KEY），无法解析 CurseForge 文件；请手动选择对应文件。");
    // 非必需远程缺件：允许取消勾选跳过。
    auto optionalMissing = importEntry("mods/optional-remote.jar", "Optional Remote", false, true, false, 1024);
    optionalMissing.platform = "modrinth";
    optionalMissing.projectId = "opt";
    optionalMissing.versionId = "v1";
    optionalMissing.missing = true;
    optionalMissing.error = QStringLiteral("下载失败，请手动选择对应文件。");
    entries << cfMissing << optionalMissing;
    env.fake.m_entries = entries;
    env.fake.reindex();
    env.fake.finishInspect();
    QTRY_VERIFY(visibleOf(env.root, "packPreviewCard"));
    QCOMPARE(env.fake.suggestedCount, 1);
    QCOMPARE(env.fake.suggestedName, QString("冒险整合包"));
    QCOMPARE(env.fake.suggestedIcon, QString("package-x-generic"));
    QCOMPARE(textOf(env.root, "packPreviewName"), QString("冒险整合包"));
    QVERIFY(textOf(env.root, "packPreviewVersion").contains(QStringLiteral("1.2.0")));
    const QString meta = textOf(env.root, "packPreviewMeta");
    QVERIFY2(meta.contains(QStringLiteral("1.20.1")) && meta.contains(QStringLiteral("Fabric 0.15.11"))
                 && meta.contains(QStringLiteral("共 4 项")),
             qPrintable(meta));
    QVERIFY(textOf(env.root, "packPreviewDescription").contains(QStringLiteral("测试描述")));
    QVERIFY(textOf(env.root, "packPreviewWarnings").contains(QStringLiteral("缺少可选文件")));
    QVERIFY(!visibleOf(env.root, "packEmptyHint"));
    QVERIFY(visibleOf(env.root, "packEntryList"));
    QTRY_VERIFY(findDeep(env.root, "packEntryCheck-0") != nullptr);
    QCOMPARE(textOf(env.root, "packEntryState-0"), QString("包内文件"));
    QCOMPARE(textOf(env.root, "packEntryState-1"), QString("远程下载"));
    QCOMPARE(textOf(env.root, "packEntryState-2"), QString("缺件"));
    QCOMPARE(textOf(env.root, "packEntryState-3"), QString("缺件"));
    QVERIFY(textOf(env.root, "packEntryDetail-1").contains(QStringLiteral("modrinth")));
    QVERIFY(textOf(env.root, "packEntryDetail-1").contains(QStringLiteral("proj1")));
    QVERIFY2(textOf(env.root, "packEntryDetail-2").contains(QStringLiteral("CurseForge")),
             qPrintable(textOf(env.root, "packEntryDetail-2")));
    QVERIFY2(textOf(env.root, "packEntryDetail-2").contains(QStringLiteral("补齐文件…")),
             qPrintable(textOf(env.root, "packEntryDetail-2")));

    // 文件选择器必须支持 *.mrpack 与 zip/7z。
    const QStringList archiveFilters = stringListOf(findDeep(env.root, "packArchiveDialog"), "nameFilters");
    const QString archiveFilterText = archiveFilters.join(QLatin1Char(' '));
    QVERIFY2(archiveFilterText.contains(QStringLiteral("*.mrpack")), qPrintable(archiveFilterText));
    QVERIFY2(archiveFilterText.contains(QStringLiteral("*.zip")), qPrintable(archiveFilterText));
    QVERIFY2(archiveFilterText.contains(QStringLiteral("*.7z")), qPrintable(archiveFilterText));

    // 锁规则与真实控制器一致：包内必需项（local=true）可取消选择；远程必需项（local=false）必须选中不能跳过。
    QVERIFY(enabledOf(env.root, "packEntryCheck-0"));
    QVERIFY(!enabledOf(env.root, "packEntryCheck-1"));
    QVERIFY(!enabledOf(env.root, "packEntryCheck-2"));
    QVERIFY(enabledOf(env.root, "packEntryCheck-3")); // 非必需远程缺件可取消勾选跳过
    // 只有远程缺件能手选补齐：包内项不显示「补齐文件…」；缺 key 的远程缺件必须显示可用按钮。
    QVERIFY(!shownOf(env.root, "packEntryRepair-0"));
    QVERIFY(shownOf(env.root, "packEntryRepair-2"));
    QVERIFY(enabledOf(env.root, "packEntryRepair-2"));
    QVERIFY(shownOf(env.root, "packEntryRepair-3"));
    QVERIFY(enabledOf(env.root, "packEntryRepair-3"));
    QVERIFY(!enabledOf(env.root, "packImportButton"));
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("2 个已勾选的缺件尚未补齐")),
             qPrintable(textOf(env.root, "packSelectionHint")));

    // 包内必需项可取消勾选再恢复：控制器不锁 local=true。
    clickCheck(findDeep(env.root, "packEntryCheck-0"), false);
    QTRY_COMPARE(env.fake.setSelectedCalls, 1);
    QCOMPARE(env.fake.lastSetSelectedIndex, 0);
    QCOMPARE(env.fake.lastSetSelectedEnabled, false);
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 3 / 4 项")));
    QCOMPARE(env.fake.m_entries.at(0).selected, false);
    clickCheck(findDeep(env.root, "packEntryCheck-0"), true);
    QTRY_COMPARE(env.fake.setSelectedCalls, 2);
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 4 / 4 项")));

    // 锁定的远程必需项（普通远程项与远程缺件）：点击不改变选中状态、不调用控制器。
    clickCheck(findDeep(env.root, "packEntryCheck-1"), false);
    clickCheck(findDeep(env.root, "packEntryCheck-2"), false);
    QTest::qWait(30);
    QCOMPARE(env.fake.setSelectedCalls, 2);
    QCOMPARE(env.fake.m_entries.at(1).selected, true);
    QCOMPARE(env.fake.m_entries.at(2).selected, true);

    // 全不选：只跳过锁定的必需远程项；包内项与非必需远程项都可取消。
    QVERIFY(click(findDeep(env.root, "packSelectNoneButton")));
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 2 / 4 项")));
    QCOMPARE(env.fake.m_entries.at(0).selected, false);
    QCOMPARE(env.fake.m_entries.at(1).selected, true);
    QCOMPARE(env.fake.m_entries.at(2).selected, true);
    QCOMPARE(env.fake.m_entries.at(3).selected, false);
    // 只剩必需远程缺件计入待补齐。
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("1 个已勾选的缺件尚未补齐")),
             qPrintable(textOf(env.root, "packSelectionHint")));
    // 全选恢复：非必需远程缺件重新计入待补齐。
    QVERIFY(click(findDeep(env.root, "packSelectAllButton")));
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 4 / 4 项")));
    QCOMPARE(env.fake.m_entries.at(3).selected, true);
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("2 个已勾选的缺件尚未补齐")),
             qPrintable(textOf(env.root, "packSelectionHint")));

    // 非必需远程缺件：取消勾选即跳过，待补齐数下降，其余保持。
    const int beforeSkip = env.fake.setSelectedCalls;
    clickCheck(findDeep(env.root, "packEntryCheck-3"), false);
    QTRY_COMPARE(env.fake.setSelectedCalls, beforeSkip + 1);
    QCOMPARE(env.fake.lastSetSelectedIndex, 3);
    QCOMPARE(env.fake.lastSetSelectedEnabled, false);
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 3 / 4 项")));
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("1 个已勾选的缺件尚未补齐")),
             qPrintable(textOf(env.root, "packSelectionHint")));

    // 必需远程缺件手选本地文件补齐：调用 replaceFile(index,url)，成功后变为「已补齐」，导入按钮解禁。
    QObject *repair = findDeep(env.root, "packEntryRepair-2");
    QVERIFY(repair);
    QVERIFY(repair->property("enabled").toBool());
    QVERIFY(invokeTwoVariants(env.pane, "applyReplacement", QVariant(2),
                              QVariant(QStringLiteral("file:///tmp/cf-fixed.jar"))));
    QTRY_COMPARE(env.fake.replaceCalls, 1);
    QCOMPARE(env.fake.lastReplaceIndex, 2);
    QCOMPARE(env.fake.lastReplaceUrl, QString("file:///tmp/cf-fixed.jar"));
    QCOMPARE(env.fake.m_entries.at(2).replacement, QString("/tmp/cf-fixed.jar"));
    QTRY_COMPARE(textOf(env.root, "packEntryState-2"), QString("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, "packImportButton"));
    QVERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 3 / 4 项")));
    QVERIFY(textOf(env.root, "packSelectionHint").contains(QStringLiteral("勾选要导入的内容")));
    QVERIFY(!textOf(env.root, "packSelectionHint").contains(QStringLiteral("尚未补齐")));
    QVERIFY(textOf(env.root, "packStatusText").contains(QStringLiteral("已选择本地文件")));

    // 实例名由父窗口回填；导入时取父窗口当前值（空则回退包内名称）。
    pane->setProperty("instanceName", QStringLiteral("我的冒险"));

    // 导入：把父窗口当前实例名、分组与预览图标传给控制器；成功后 completed()。
    QVERIFY(click(findDeep(env.root, "packImportButton")));
    QTRY_COMPARE(env.fake.importCalls, 1);
    QCOMPARE(env.fake.lastImportName, QString("我的冒险"));
    QCOMPARE(env.fake.lastImportGroup, QString("生存"));
    QCOMPARE(env.fake.lastImportIcon, QString("package-x-generic"));
    QVERIFY(env.fake.busy());
    QVERIFY(visibleOf(env.root, "packCancelButton"));
    QVERIFY(!enabledOf(env.root, "packImportButton"));
    env.fake.finishImportSuccess(QStringLiteral("inst-42"));
    QTRY_COMPARE(env.fake.completedCount, 1);
    QCOMPARE(env.pane->property("importedInstanceId").toString(), QString("inst-42"));
    QCOMPARE(env.fake.suggestedCount, 1); // 清空预览不重复发 suggested
}

void PackUiTests::importCancelFailureRepairRetry()
{
    PaneEnv env;
    QVERIFY2(env.load(), "PackImportPane 未加载");
    QObject *pane = env.pane;
    pane->setProperty("instanceName", QStringLiteral("重试实例"));
    QObject::connect(pane, SIGNAL(completed()), &env.fake, SLOT(noteCompleted()));

    findDeep(env.root, "packSourceField")->setProperty("text", QStringLiteral("https://example.invalid/pack.7z"));
    QVERIFY(click(findDeep(env.root, "packInspectButton")));
    QCOMPARE(env.fake.inspectCalls, QStringList{QStringLiteral("https://example.invalid/pack.7z")});
    env.fake.m_preview = adventurePreview();
    env.fake.m_entries = adventureEntries();
    env.fake.reindex();
    env.fake.finishInspect();
    QTRY_VERIFY(enabledOf(env.root, "packImportButton"));

    // 第一次导入 → 用户取消：清空进度、保留预览、可重试；取消文案不按失败展示。
    QVERIFY(click(findDeep(env.root, "packImportButton")));
    QTRY_COMPARE(env.fake.importCalls, 1);
    QVERIFY(click(findDeep(env.root, "packCancelButton")));
    QCOMPARE(env.fake.cancelCalls, 1);
    QTRY_VERIFY(textOf(env.root, "packStatusText").contains(QStringLiteral("正在取消")));
    QVERIFY(!enabledOf(env.root, "packCancelButton"));
    env.fake.finishImportCancelled();
    QTRY_COMPARE(textOf(env.root, "packStatusText"), QString("已取消，原始文件未改变。"));
    QTRY_VERIFY(!env.fake.busy());
    QVERIFY(!visibleOf(env.root, "packCancelButton"));
    QVERIFY(enabledOf(env.root, "packImportButton"));
    QTRY_VERIFY(visibleOf(env.root, "packPreviewCard"));

    // 第二次导入 → 有文件未取得：包内缺件（不能手选，只能重新检查来源或跳过）与远程缺件（可手选补齐）同时出现。
    QVERIFY(click(findDeep(env.root, "packImportButton")));
    QTRY_COMPARE(env.fake.importCalls, 2);
    auto config = importEntry("config", "config", true, true, true, 1234);
    auto localMissing = importEntry("mods/local.jar", "Local Mod", true, true, true, 2048);
    localMissing.missing = true;
    localMissing.error = QStringLiteral("包内文件损坏，请重新检查来源。");
    localMissing.selected = true;
    auto remoteMissing = importEntry("mods/remote.jar", "Remote Mod", true, true, false, 4096);
    remoteMissing.platform = "curseforge";
    remoteMissing.projectId = "123456";
    remoteMissing.versionId = "7890123";
    remoteMissing.missing = true;
    remoteMissing.error = QStringLiteral("缺少 CurseForge API Key（CURSEFORGE_API_KEY），无法解析 CurseForge 文件；请手动选择对应文件。");
    remoteMissing.selected = true;
    env.fake.finishImportFailure(QStringLiteral("有 2 个文件未能取得，请在列表中手动补齐后重试。"),
                                 {config, localMissing, remoteMissing});
    QTRY_COMPARE(textOf(env.root, "packStatusText"), QString("有 2 个文件未能取得，请在列表中手动补齐后重试。"));
    QTRY_COMPARE(textOf(env.root, "packEntryState-1"), QString("缺件"));
    QCOMPARE(textOf(env.root, "packEntryState-2"), QString("缺件"));
    // 只有远程缺件计入待补齐并阻塞导入；包内缺件不显示补齐按钮，只能重新检查来源或取消勾选跳过。
    QVERIFY(!enabledOf(env.root, "packImportButton"));
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("1 个已勾选的缺件尚未补齐")),
             qPrintable(textOf(env.root, "packSelectionHint")));
    QVERIFY(textOf(env.root, "packEntryDetail-1").contains(QStringLiteral("包内文件损坏")));
    QVERIFY(textOf(env.root, "packEntryDetail-1").contains(QStringLiteral("重新检查整合包来源")));
    QVERIFY(textOf(env.root, "packEntryDetail-2").contains(QStringLiteral("CurseForge")));
    QVERIFY(textOf(env.root, "packEntryDetail-2").contains(QStringLiteral("补齐文件…")));
    QVERIFY(!shownOf(env.root, "packEntryRepair-1")); // 包内缺件不能手选替换
    QVERIFY(shownOf(env.root, "packEntryRepair-2")); // 远程缺件（含缺 key）可手选
    QVERIFY(enabledOf(env.root, "packEntryRepair-2"));
    QVERIFY(!enabledOf(env.root, "packEntryCheck-2")); // 必需远程项必须选中，不能跳过
    QVERIFY(enabledOf(env.root, "packEntryCheck-1")); // 包内项均可取消选择（即使必需）

    // 包内必需项也能取消勾选跳过；远程必需项不能跳过。
    clickCheck(findDeep(env.root, "packEntryCheck-1"), false);
    QTRY_COMPARE(env.fake.setSelectedCalls, 1);
    QCOMPARE(env.fake.lastSetSelectedIndex, 1);
    QCOMPARE(env.fake.lastSetSelectedEnabled, false);
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 2 / 3 项")));
    QCOMPARE(env.fake.m_entries.at(1).selected, false);
    clickCheck(findDeep(env.root, "packEntryCheck-1"), true);
    QTRY_COMPARE(env.fake.setSelectedCalls, 2);
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 3 / 3 项")));

    // 手选替换失败（控制器拒绝不可读取的文件）：显示错误、按钮仍可用，可再次更换。
    env.fake.rejectReplace = true;
    QVERIFY(invokeTwoVariants(env.pane, "applyReplacement", QVariant(2),
                              QVariant(QStringLiteral("file:///tmp/not-readable.jar"))));
    QCOMPARE(env.fake.replaceCalls, 1);
    QVERIFY2(textOf(env.root, "packStatusText").contains(QStringLiteral("请选择可读取的本地文件")),
             qPrintable(textOf(env.root, "packStatusText")));
    QTRY_COMPARE(textOf(env.root, "packEntryState-2"), QString("缺件"));
    QVERIFY(!enabledOf(env.root, "packImportButton")); // 仍未补齐
    QVERIFY(shownOf(env.root, "packEntryRepair-2"));
    QVERIFY(enabledOf(env.root, "packEntryRepair-2")); // 按钮未卡死
    env.fake.rejectReplace = false;

    // 更换为可读取文件：缺件转为「已补齐」，导入按钮解禁。
    QVERIFY(invokeTwoVariants(env.pane, "applyReplacement", QVariant(2),
                              QVariant(QStringLiteral("file:///tmp/remote-fixed.jar"))));
    QCOMPARE(env.fake.replaceCalls, 2);
    QCOMPARE(env.fake.lastReplaceIndex, 2);
    QCOMPARE(env.fake.lastReplaceUrl, QString("file:///tmp/remote-fixed.jar"));
    QCOMPARE(env.fake.m_entries.at(2).replacement, QString("/tmp/remote-fixed.jar"));
    QTRY_COMPARE(textOf(env.root, "packEntryState-2"), QString("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, "packImportButton"));
    QVERIFY(!enabledOf(env.root, "packEntryCheck-2")); // 补齐后仍是必需远程项，仍不可跳过
    QVERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 3 / 3 项")));
    // 包内缺件不阻塞导入，但提示重新检查来源或取消勾选；它不能手选补齐。
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("包内文件缺少")),
             qPrintable(textOf(env.root, "packSelectionHint")));
    QVERIFY(textOf(env.root, "packSelectionHint").contains(QStringLiteral("重新检查整合包来源")));
    QVERIFY(!textOf(env.root, "packSelectionHint").contains(QStringLiteral("尚未补齐")));
    QVERIFY(textOf(env.root, "packStatusText").contains(QStringLiteral("已选择本地文件")));

    // 包内缺件可取消勾选跳过：跳过之后提示回到普通状态，导入仍可用。
    clickCheck(findDeep(env.root, "packEntryCheck-1"), false);
    QTRY_VERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 2 / 3 项")));
    QVERIFY2(textOf(env.root, "packSelectionHint").contains(QStringLiteral("勾选要导入的内容")),
             qPrintable(textOf(env.root, "packSelectionHint")));
    QVERIFY(!textOf(env.root, "packSelectionHint").contains(QStringLiteral("尚未补齐")));
    QVERIFY(enabledOf(env.root, "packImportButton"));

    // 修复后再次导入：手选文件未通过校验（大小/哈希不符）→ 又回到缺件；可「更换文件…」再修复并重试。
    QVERIFY(click(findDeep(env.root, "packImportButton")));
    QTRY_COMPARE(env.fake.importCalls, 3);
    auto retriedConfig = importEntry("config", "config", true, true, true, 1234);
    auto retriedRemote = importEntry("mods/remote.jar", "Remote Mod", true, true, false, 4096);
    retriedRemote.platform = "curseforge";
    retriedRemote.projectId = "123456";
    retriedRemote.versionId = "7890123";
    retriedRemote.missing = true;
    retriedRemote.error = QStringLiteral("手选文件校验失败：大小或哈希不匹配。");
    retriedRemote.replacement = QStringLiteral("/tmp/remote-fixed.jar");
    env.fake.finishImportFailure(QStringLiteral("有 1 个文件未能取得，请在列表中手动补齐后重试。"),
                                 {retriedConfig, retriedRemote});
    QTRY_COMPARE(textOf(env.root, "packEntryState-1"), QString("缺件"));
    QVERIFY(!enabledOf(env.root, "packImportButton")); // 再次阻塞，等待更换文件
    QVERIFY(shownOf(env.root, "packEntryRepair-1"));
    QVERIFY(enabledOf(env.root, "packEntryRepair-1"));
    QCOMPARE(findDeep(env.root, "packEntryRepair-1")->property("text").toString(), QString("更换文件…"));
    QVERIFY(textOf(env.root, "packEntryDetail-1").contains(QStringLiteral("更换文件…")));
    QVERIFY(invokeTwoVariants(env.pane, "applyReplacement", QVariant(1),
                              QVariant(QStringLiteral("file:///tmp/remote-fixed2.jar"))));
    QCOMPARE(env.fake.replaceCalls, 3);
    QCOMPARE(env.fake.lastReplaceIndex, 1);
    QTRY_COMPARE(textOf(env.root, "packEntryState-1"), QString("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, "packImportButton"));
    QVERIFY(click(findDeep(env.root, "packImportButton")));
    QTRY_COMPARE(env.fake.importCalls, 4);
    env.fake.finishImportSuccess(QStringLiteral("inst-99"));
    QTRY_COMPARE(env.fake.completedCount, 1);
    QCOMPARE(env.pane->property("importedInstanceId").toString(), QString("inst-99"));
}

// 作者提供的名称、作者描述与预览列表内容属于直通数据：即使文本恰好等于稳定键、包含 %1 或等号，
// 也只按原样显示/传出，不能被语言表查找、QString::arg 参数扩展或「键=值」切分；同一界面上的
// 固定文案仍由 zh_CN 底包渲染中文，证明语言表确实生效。
void PackUiTests::importPreviewKeepsAuthorContentLiteral()
{
    PaneEnv env;
    QVERIFY2(env.load(), "PackImportPane 未加载");
    QTRY_VERIFY(enabledOf(env.root, "packInspectButton"));
    // 选一个同界面确实会渲染的稳定键：按钮文案「开始导入」就是该键的 zh_CN 值。
    const QString keyLike = QStringLiteral("pack.import.import.start");
    const QString percentAndEquals = QStringLiteral("作者说明 %1 = 原样保留");
    QTRY_COMPARE(textOf(env.root, "packImportButton"), QStringLiteral("开始导入"));
    QObject::connect(env.pane, SIGNAL(suggested(QString,QString)), &env.fake, SLOT(noteSuggested(QString,QString)));

    findDeep(env.root, "packSourceField")->setProperty("text", QStringLiteral("/tmp/literal-content.7z"));
    QVERIFY(click(findDeep(env.root, "packInspectButton")));
    QCOMPARE(env.fake.inspectCalls.size(), 1);
    QVariantMap preview = adventurePreview();
    preview.insert("name", keyLike);                                     // 名称等于稳定键
    preview.insert("version", QStringLiteral("1.2.0=%1"));               // 版本含 = 与 %1
    preview.insert("description", keyLike + QStringLiteral(" ") + percentAndEquals); // 描述含键、%1 与 =
    preview.insert("warnings", QVariantList{keyLike, percentAndEquals});  // 警告项等于键、含 %1 与 =
    env.fake.m_preview = preview;
    auto localConfig = importEntry(QStringLiteral("mods/%1 = 原样.jar"), QString(), true, true, true, 1234);
    auto titledConfig = importEntry(QStringLiteral("config/author.txt"), keyLike, true, true, true, 100);
    auto remote = importEntry(QStringLiteral("mods/remote.jar"), QStringLiteral("远程 %1 = 原样"), true, true, false, 2048);
    remote.platform = keyLike;
    remote.projectId = QStringLiteral("proj%1");
    remote.versionId = QStringLiteral("ver=1");
    env.fake.m_entries = {localConfig, titledConfig, remote};
    env.fake.reindex();
    env.fake.finishInspect();

    QTRY_VERIFY(visibleOf(env.root, "packPreviewCard"));
    QCOMPARE(env.fake.suggestedName, keyLike); // 建议实例名也原样传出，不查表
    QCOMPARE(textOf(env.root, "packPreviewName"), keyLike);
    QCOMPARE(textOf(env.root, "packPreviewVersion"), QStringLiteral("版本 1.2.0=%1"));
    QCOMPARE(textOf(env.root, "packPreviewDescription"), keyLike + QStringLiteral(" ") + percentAndEquals);
    // 警告模板本身仍是中文；只有作者内容原样拼入，且不会被二次展开。
    QCOMPARE(textOf(env.root, "packPreviewWarnings"),
             QStringLiteral("注意：") + keyLike + QStringLiteral("；") + percentAndEquals);
    QTRY_VERIFY(visibleOf(env.root, "packEntryList"));
    QTRY_VERIFY(findDeep(env.root, "packEntryTitle-0") != nullptr);
    // 标题缺省回退到包内路径；标题/平台/项目/版本即使等于键或含 %1、=，也原样显示。
    QCOMPARE(textOf(env.root, "packEntryTitle-0"), QStringLiteral("mods/%1 = 原样.jar"));
    QCOMPARE(textOf(env.root, "packEntryTitle-1"), keyLike);
    QCOMPARE(textOf(env.root, "packEntryTitle-2"), QStringLiteral("远程 %1 = 原样"));
    QCOMPARE(textOf(env.root, "packEntryState-0"), QStringLiteral("包内文件"));
    QCOMPARE(textOf(env.root, "packEntryState-2"), QStringLiteral("远程下载"));
    QCOMPARE(textOf(env.root, "packEntryDetail-2"),
             QStringLiteral("平台 ") + keyLike + QStringLiteral(" · 项目 proj%1 · 版本 ver=1；导入时联网获取。"));
    QVERIFY(textOf(env.root, "packEntriesHeader").contains(QStringLiteral("已选 3 / 3 项")));
    QVERIFY(enabledOf(env.root, "packImportButton"));

    // 作者描述本身恰好等于稳定键时也不查表：仍是键原文，而不是「开始导入」。
    preview.insert("description", keyLike);
    env.fake.m_preview = preview;
    env.fake.finishInspect();
    QTRY_COMPARE(textOf(env.root, "packPreviewDescription"), keyLike);
}

void PackUiTests::exportPrepareEditAndExport()
{
    ExportEnv env;
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    // 仅创建、未 show：不读取实例（required property 已通过 createWithInitialProperties 注入）。
    QCOMPARE(env.fake.prepareCalls.size(), 0);
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    QCOMPARE(env.fake.prepareCalls.first(), QString("inst-1"));
    QVERIFY(env.fake.busy());
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportProgressBar"));
    QVERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(!enabledOf(env.win.data(), "packExportNameField"));
    QVERIFY(textOf(env.win.data(), "packExportEmptyHint").contains(QStringLiteral("正在读取实例文件")));

    // 读取完成：编辑字段与实例信息回填；默认只有目录配置被选中，模组未选且无 ID → 阻止导出。
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {
        exportDir("config", true),
        exportDir("logs", false),
        exportMod("alpha.jar", false),
        exportMod("beta.jar", false),
        exportMod("gamma.jar", true),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QCOMPARE(findDeep(env.win.data(), "packExportNameField")->property("text").toString(), QString("测试实例"));
    QCOMPARE(findDeep(env.win.data(), "packExportVersionField")->property("text").toString(), QString("2.0.0"));
    QCOMPARE(findDeep(env.win.data(), "packExportIconField")->property("text").toString(), QString("package-x-generic"));
    QCOMPARE(findDeep(env.win.data(), "packExportDescription")->property("text").toString(), QString("原描述"));
    QVERIFY(visibleOf(env.win.data(), "packExportInstanceInfo"));
    QVERIFY(textOf(env.win.data(), "packExportInstanceInfo").contains(QStringLiteral("游戏版本 1.20.1")));
    QVERIFY(textOf(env.win.data(), "packExportInstanceInfo").contains(QStringLiteral("Fabric 0.15.11")));
    QVERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY2(textOf(env.win.data(), "packExportHint").contains(QStringLiteral("2 个模组未放入 data 且来源 ID 不完整")),
             qPrintable(textOf(env.win.data(), "packExportHint")));
    QTRY_VERIFY(findDeep(env.win.data(), "packExportCheck-2") != nullptr);
    QCOMPARE(textOf(env.win.data(), "packExportState-0"), QString("放入 data"));
    QCOMPARE(textOf(env.win.data(), "packExportState-1"), QString("不导出"));
    QCOMPARE(textOf(env.win.data(), "packExportState-2"), QString("ID 不完整"));
    QCOMPARE(textOf(env.win.data(), "packExportState-4"), QString("放入 data"));

    // 手填来源 ID：选择平台 + 填项目/版本后提交，该模组转为写入 mods.txt，仍剩 1 个未补全。
    QObject *platform = findDeep(env.win.data(), "packExportPlatform-2");
    QObject *project = findDeep(env.win.data(), "packExportProject-2");
    QObject *version = findDeep(env.win.data(), "packExportVersion-2");
    QVERIFY(platform && project && version);
    platform->setProperty("currentIndex", 1); // modrinth
    project->setProperty("text", QStringLiteral("projA"));
    version->setProperty("text", QStringLiteral("verA"));
    QVERIFY(QMetaObject::invokeMethod(version, "editingFinished"));
    QTRY_COMPARE(env.fake.modIdCalls.size(), 1);
    QCOMPARE(env.fake.modIdCalls.first().index, 2);
    QCOMPARE(env.fake.modIdCalls.first().platform, QString("modrinth"));
    QCOMPARE(env.fake.modIdCalls.first().projectId, QString("projA"));
    QCOMPARE(env.fake.modIdCalls.first().versionId, QString("verA"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportState-2"), QString("写入 mods.txt"));
    QVERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(textOf(env.win.data(), "packExportHint").contains(QStringLiteral("1 个模组未放入 data 且来源 ID 不完整")));

    // beta 勾选「放入 data」→ 无未补全模组，导出可用；摘要计数正确。
    clickCheck(findDeep(env.win.data(), "packExportCheck-3"), true);
    QTRY_COMPARE(env.fake.selectExportCalls, 1);
    QCOMPARE(env.fake.lastSelectExportIndex, 3);
    QCOMPARE(env.fake.lastSelectExportEnabled, true);
    QTRY_VERIFY(enabledOf(env.win.data(), "packExportStartButton"));
    const QString hint = textOf(env.win.data(), "packExportHint");
    QVERIFY2(hint.contains(QStringLiteral("放入 data：3 项")) && hint.contains(QStringLiteral("写入 mods.txt：1 个远程模组"))
                 && hint.contains(QStringLiteral("不导出：1 项")),
             qPrintable(hint));

    // 作者编辑名称、版本、图标、描述后导出；对话框传 file:// URL，这里直接验证 exportTo 契约。
    findDeep(env.win.data(), "packExportNameField")->setProperty("text", QStringLiteral("我的整合包"));
    findDeep(env.win.data(), "packExportVersionField")->setProperty("text", QStringLiteral("2.1.0"));
    findDeep(env.win.data(), "packExportIconField")->setProperty("text", QStringLiteral("custom-icon"));
    findDeep(env.win.data(), "packExportDescription")->setProperty("text", QStringLiteral("新描述\n第二行"));
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/out.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 1);
    QCOMPARE(env.fake.lastExportUrl, QString("file:///tmp/out.7z"));
    QCOMPARE(env.fake.lastExportName, QString("我的整合包"));
    QCOMPARE(env.fake.lastExportIcon, QString("custom-icon"));
    QCOMPARE(env.fake.lastExportDescription, QString("新描述\n第二行"));
    QCOMPARE(env.fake.lastExportVersion, QString("2.1.0"));
    QVERIFY(env.fake.busy());
    QVERIFY(visibleOf(env.win.data(), "packExportCancelButton"));
    QVERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(!enabledOf(env.win.data(), "packExportNameField"));

    // 导出成功：显示路径与成功状态，按钮恢复可用。
    env.fake.finishExport(QStringLiteral("/tmp/out.7z"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportStatusText"), QString("已导出：/tmp/out.7z"));
    QCOMPARE(env.win->property("exportedPath").toString(), QString("/tmp/out.7z"));
    QTRY_VERIFY(!env.fake.busy());
    QVERIFY(!visibleOf(env.win.data(), "packExportCancelButton"));
    QVERIFY(enabledOf(env.win.data(), "packExportStartButton"));
}

// 作者描述（导出窗口回填的原始描述）同样是直通数据：编辑框与导出传参都保持原串，
// 等号、%1 与稳定键原文不会被语言表查找或参数扩展。
void PackUiTests::exportKeepsAuthorDescriptionLiteral()
{
    ExportEnv env;
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    // 选一个同窗口固定按钮会渲染的稳定键：「开始导出…」是该键的 zh_CN 值。
    const QString keyLike = QStringLiteral("pack.export.export.start");
    const QString authorDescription = QStringLiteral("pack.export.export.start %1 = 原作者描述");
    QVariantMap info = exportInfoMap();
    info.insert("name", keyLike);
    info.insert("version", QStringLiteral("2.0.0=%1"));
    info.insert("description", authorDescription);
    env.fake.m_exportInfo = info;
    env.fake.m_exportItems = {
        exportDir("config", true),
        exportMod("alpha.jar", true, "modrinth", "pA", "vA"),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportStartButton"), QStringLiteral("开始导出…"));
    // 原描述与预填字段原样显示：不查表、不展开 %1、不按 = 切分。
    QCOMPARE(findDeep(env.win.data(), "packExportNameField")->property("text").toString(), keyLike);
    QCOMPARE(findDeep(env.win.data(), "packExportVersionField")->property("text").toString(), QStringLiteral("2.0.0=%1"));
    QCOMPARE(findDeep(env.win.data(), "packExportDescription")->property("text").toString(), authorDescription);
    QVERIFY(enabledOf(env.win.data(), "packExportStartButton"));
    // 不改描述直接导出：传给控制器的仍是原串（内容等于键、含 %1 与 =）。
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/literal.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 1);
    QCOMPARE(env.fake.lastExportName, keyLike);
    QCOMPARE(env.fake.lastExportVersion, QStringLiteral("2.0.0=%1"));
    QCOMPARE(env.fake.lastExportDescription, authorDescription);
}

void PackUiTests::exportIdentifyGuardsCancelRetry()
{
    ExportEnv env;
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {
        exportDir("config", true),
        exportMod("alpha.jar", false),
        exportMod("beta.jar", false),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(!enabledOf(env.win.data(), "packExportStartButton"));

    // 直接调用 exportTo 也受「未补全 ID」守卫：不会调用控制器。
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/x.7z"))));
    QCOMPARE(env.fake.exportCalls, 0);
    QVERIFY2(textOf(env.win.data(), "packExportStatusText").contains(QStringLiteral("缺少完整来源 ID")),
             qPrintable(textOf(env.win.data(), "packExportStatusText")));

    // 识别模组：进入 busy；完成后 alpha 获得完整 ID（写入 mods.txt），beta 识别失败保留提示。
    QVERIFY(click(findDeep(env.win.data(), "packIdentifyButton")));
    QTRY_COMPARE(env.fake.identifyCalls, 1);
    QVERIFY(env.fake.busy());
    QVERIFY(!enabledOf(env.win.data(), "packIdentifyButton"));
    QVERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(visibleOf(env.win.data(), "packExportCancelButton"));
    QVERIFY(textOf(env.win.data(), "packExportStatusText").contains(QStringLiteral("按文件指纹查找模组")));
    auto alpha = exportMod("alpha.jar", false, "modrinth", "pA", "vA");
    auto beta = exportMod("beta.jar", false);
    beta.error = QStringLiteral("未找到匹配模组");
    env.fake.finishIdentify(QStringLiteral("已识别 1 个，1 个需手填 ID 或勾选随包保存。"), {exportDir("config", true), alpha, beta});
    QTRY_COMPARE(textOf(env.win.data(), "packExportStatusText"), QString("已识别 1 个，1 个需手填 ID 或勾选随包保存。"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportState-1"), QString("写入 mods.txt"));
    QCOMPARE(textOf(env.win.data(), "packExportState-2"), QString("ID 不完整"));
    QVERIFY(textOf(env.win.data(), "packExportItemError-2").contains(QStringLiteral("识别失败：未找到匹配模组")));
    QVERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(textOf(env.win.data(), "packExportHint").contains(QStringLiteral("1 个模组未放入 data 且来源 ID 不完整")));
    QTRY_VERIFY(enabledOf(env.win.data(), "packIdentifyButton"));

    // 再次识别 → 取消：显示已取消文案，不当作失败；仍可重试。
    QVERIFY(click(findDeep(env.win.data(), "packIdentifyButton")));
    QTRY_COMPARE(env.fake.identifyCalls, 2);
    QVERIFY(click(findDeep(env.win.data(), "packExportCancelButton")));
    QCOMPARE(env.fake.cancelCalls, 1);
    QTRY_VERIFY(textOf(env.win.data(), "packExportStatusText").contains(QStringLiteral("正在取消")));
    env.fake.finishIdentifyCancelled();
    QTRY_COMPARE(textOf(env.win.data(), "packExportStatusText"), QString("已取消，原始文件未改变。"));
    QTRY_VERIFY(!env.fake.busy());
    QVERIFY(!visibleOf(env.win.data(), "packExportCancelButton"));
    QVERIFY(enabledOf(env.win.data(), "packIdentifyButton"));

    // 重试识别，再勾选 beta 放入 data → 可以导出。
    QVERIFY(click(findDeep(env.win.data(), "packIdentifyButton")));
    QTRY_COMPARE(env.fake.identifyCalls, 3);
    env.fake.finishIdentify(QStringLiteral("已识别 1 个，1 个需手填 ID 或勾选随包保存。"),
                            {exportDir("config", true), alpha, beta});
    QTRY_VERIFY(!env.fake.busy());
    QTRY_VERIFY(!enabledOf(env.win.data(), "packExportStartButton"));
    clickCheck(findDeep(env.win.data(), "packExportCheck-2"), true);
    QTRY_COMPARE(env.fake.selectExportCalls, 1);
    QTRY_VERIFY(enabledOf(env.win.data(), "packExportStartButton"));

    // 导出失败：显示错误、保留数据、可重试。
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/out.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 1);
    env.fake.finishExportFailure(QStringLiteral("导出失败，请检查保存位置。"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportStatusText"), QString("导出失败，请检查保存位置。"));
    QTRY_VERIFY(!env.fake.busy());
    QVERIFY(enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/out.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 2);
    env.fake.finishExport(QStringLiteral("/tmp/out.7z"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportStatusText"), QString("已导出：/tmp/out.7z"));
    QCOMPARE(env.win->property("exportedPath").toString(), QString("/tmp/out.7z"));

    // 关闭正在导出的窗口：取消本窗口任务（不留下无人接收的任务）。
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/out2.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 3);
    QVERIFY(env.fake.busy());
    QMetaObject::invokeMethod(env.win.data(), "close");
    QTest::qWait(30);
    env.win.reset();
    QCoreApplication::processEvents();
    QCOMPARE(env.fake.cancelCalls, 2);
    env.fake.finishExportCancelled();
}

// 手填多个模组来源 ID：真实控制器每次 setModIds 都会发 exportChanged 刷新条目。
// 验证委托不被重建、焦点不丢，且未提交的输入在刷新后仍保留，全部提交后可导出。
void PackUiTests::exportKeepsManualIdsAcrossRefresh()
{
    ExportEnv env;
    QVERIFY2(env.create(QStringLiteral("inst-1")), "PackExportWindow 未加载");
    env.win->setProperty("width", 960);
    env.win->setProperty("height", 1300);
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {
        exportDir("config", true),
        exportMod("beta.jar", false),
        exportMod("gamma.jar", false),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(findDeep(env.win.data(), "packExportProject-1") != nullptr);

    auto *window = qobject_cast<QWindow *>(env.win.data());
    QVERIFY(window);
    auto item = [&](const char *name) { return qobject_cast<QQuickItem *>(findDeep(env.win.data(), name)); };
    QObject *platform1 = findDeep(env.win.data(), "packExportPlatform-1");
    QQuickItem *project1 = item("packExportProject-1");
    QQuickItem *version1 = item("packExportVersion-1");
    QObject *platform2 = findDeep(env.win.data(), "packExportPlatform-2");
    QQuickItem *project2 = item("packExportProject-2");
    QQuickItem *version2 = item("packExportVersion-2");
    QVERIFY(platform1 && project1 && version1 && platform2 && project2 && version2);

    // 第 1 行：选 modrinth、输入项目；焦点移到版本框时项目提交并触发 exportChanged。
    // 稳定模型不重建委托：版本框保持焦点，可继续输入版本，两个值都不丢。
    platform1->setProperty("currentIndex", 1); // modrinth
    project1->forceActiveFocus();
    QTest::qWait(30);
    typeText(window, QStringLiteral("pBeta"));
    QTRY_COMPARE(project1->property("text").toString(), QString("pBeta"));
    version1->forceActiveFocus();
    QTest::qWait(40);
    QVERIFY2(findDeep(env.win.data(), "packExportVersion-1") == version1, "项目提交刷新后版本框被重建");
    typeText(window, QStringLiteral("vBeta"));
    QTRY_COMPARE(version1->property("text").toString(), QString("vBeta"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportProject-1"), QString("pBeta"));

    // 第 2 行：输入项目（尚未提交）后，由控制器 exportChanged 刷新（勾选 config 触发 selectExport）。
    // 未提交的项目输入必须保留，正在编辑的委托不被重建。
    project2->forceActiveFocus(); // 第 1 行版本失焦提交 vBeta
    QTest::qWait(40);
    QTRY_COMPARE(textOf(env.win.data(), "packExportState-1"), QString("写入 mods.txt"));
    typeText(window, QStringLiteral("pGamma"));
    QTRY_COMPARE(project2->property("text").toString(), QString("pGamma"));
    QVERIFY(QMetaObject::invokeMethod(&env.fake, "selectExport", Q_ARG(int, 0), Q_ARG(bool, false)));
    QTRY_VERIFY(!env.fake.m_exportItems.at(0).selected);
    QTest::qWait(20);
    QVERIFY2(findDeep(env.win.data(), "packExportProject-2") == project2, "刷新后第 2 行委托被重建");
    QCOMPARE(project2->property("text").toString(), QString("pGamma")); // 未提交草稿保留
    QVERIFY(QMetaObject::invokeMethod(&env.fake, "selectExport", Q_ARG(int, 0), Q_ARG(bool, true)));
    QTRY_VERIFY(env.fake.m_exportItems.at(0).selected);
    QTest::qWait(20);
    QCOMPARE(project2->property("text").toString(), QString("pGamma"));

    // 第 2 行：选 curseforge、焦点移到版本框 → 项目提交（版本仍缺）；再输入版本并提交。
    platform2->setProperty("currentIndex", 2); // curseforge
    version2->forceActiveFocus();
    QTest::qWait(40);
    QTRY_COMPARE(textOf(env.win.data(), "packExportState-2"), QString("ID 不完整"));
    typeText(window, QStringLiteral("vGamma"));
    QTRY_COMPARE(version2->property("text").toString(), QString("vGamma"));
    QVERIFY(QMetaObject::invokeMethod(version2, "editingFinished"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportState-2"), QString("写入 mods.txt"));

    // 两行手填 ID 都完整落到控制器；第 1 行与第 2 行的平台/项目/版本均正确、未互换或丢失。
    bool betaSeen = false;
    for (const auto &call : env.fake.modIdCalls) {
        if (call.index == 1 && call.platform == QStringLiteral("modrinth")
            && call.projectId == QStringLiteral("pBeta") && call.versionId == QStringLiteral("vBeta"))
            betaSeen = true;
    }
    QVERIFY2(betaSeen, "第 1 行手填 ID 未完整提交");
    QVERIFY(!env.fake.modIdCalls.isEmpty());
    QCOMPARE(env.fake.modIdCalls.last().index, 2);
    QCOMPARE(env.fake.modIdCalls.last().platform, QString("curseforge"));
    QCOMPARE(env.fake.modIdCalls.last().projectId, QString("pGamma"));
    QCOMPARE(env.fake.modIdCalls.last().versionId, QString("vGamma"));
    QCOMPARE(env.fake.m_exportItems.at(1).platform, QString("modrinth"));
    QCOMPARE(env.fake.m_exportItems.at(1).projectId, QString("pBeta"));
    QCOMPARE(env.fake.m_exportItems.at(1).versionId, QString("vBeta"));
    QCOMPARE(env.fake.m_exportItems.at(2).platform, QString("curseforge"));
    QCOMPARE(env.fake.m_exportItems.at(2).projectId, QString("pGamma"));
    QCOMPARE(env.fake.m_exportItems.at(2).versionId, QString("vGamma"));
    QTRY_VERIFY(enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(textOf(env.win.data(), "packExportHint").contains(QStringLiteral("写入 mods.txt：2 个远程模组")));
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/ids.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 1);
}

// 两个导出窗口共享同一控制器：各自只处理自己的进度与取消，不显示/取消/改写另一个窗口的任务与结果。
void PackUiTests::exportWindowsKeepOwnTasks()
{
    ExportEnv env;
    QVERIFY2(env.create(QStringLiteral("inst-1")), "PackExportWindow 未加载");
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    env.fake.m_exportInfo = exportInfoMap(QStringLiteral("inst-1"));
    env.fake.m_exportItems = {
        exportDir("config", true),
        exportMod("alpha.jar", false, "modrinth", "pA", "vA"),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(enabledOf(env.win.data(), "packExportStartButton"));

    // A 窗口发起导出。
    QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/a.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 1);
    QVERIFY(env.fake.busy());
    QVERIFY(visibleOf(env.win.data(), "packExportProgressBar"));
    QVERIFY(visibleOf(env.win.data(), "packExportCancelButton"));
    QVERIFY(textOf(env.win.data(), "packExportStatusText").contains(QStringLiteral("正在压缩整合包")));

    // 第二个导出窗口：控制器被 A 的导出占用时只等待；不抢占、不显示 A 的进度/取消/状态。
    QVERIFY2(env.createSecond(QStringLiteral("inst-1")), "第二个 PackExportWindow 未加载");
    env.showSecond();
    QTest::qWait(80);
    QCOMPARE(env.fake.prepareCalls.size(), 1);
    QVERIFY(!visibleOf(env.win2.data(), "packExportProgressBar"));
    QVERIFY(!visibleOf(env.win2.data(), "packExportCancelButton"));
    QVERIFY(visibleOf(env.win2.data(), "packExportOtherTaskHint"));
    QVERIFY(!textOf(env.win2.data(), "packExportStatusText").contains(QStringLiteral("正在压缩整合包")));
    QVERIFY(!enabledOf(env.win2.data(), "packExportStartButton"));
    QVERIFY(!enabledOf(env.win2.data(), "packExportReloadButton"));
    // 直接调用 B 的取消函数也不能取消 A 的任务（B 没有自己的任务）。
    QMetaObject::invokeMethod(env.win2.data(), "cancelOperation");
    QTest::qWait(20);
    QCOMPARE(env.fake.cancelCalls, 0);

    // 关闭等待中的 B 窗口不会取消 A 的导出。
    QMetaObject::invokeMethod(env.win2.data(), "close");
    QTest::qWait(40);
    QCOMPARE(env.fake.cancelCalls, 0);
    QVERIFY(env.fake.busy());
    QVERIFY(visibleOf(env.win.data(), "packExportCancelButton"));

    // A 的导出成功只写入 A：B 不受 A 的 exported 结果影响。
    env.fake.finishExport(QStringLiteral("/tmp/a.7z"));
    QTRY_COMPARE(textOf(env.win.data(), "packExportStatusText"), QString("已导出：/tmp/a.7z"));
    QCOMPARE(env.win->property("exportedPath").toString(), QString("/tmp/a.7z"));
    QTest::qWait(40);
    QCOMPARE(env.win2->property("exportedPath").toString(), QString());
    QVERIFY(!textOf(env.win2.data(), "packExportStatusText").contains(QStringLiteral("已导出")));
    env.win2.reset();
    QCoreApplication::processEvents();
    QCOMPARE(env.fake.cancelCalls, 0);

    // 反过来：第二个窗口开始读取实例；A 不显示它的进度/取消/状态，关闭 A 也不能取消它的任务。
    QVERIFY2(env.createSecond(QStringLiteral("inst-1")), "第二个 PackExportWindow 未加载");
    env.showSecond();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 2);
    QVERIFY(env.fake.busy());
    QVERIFY(visibleOf(env.win2.data(), "packExportProgressBar"));
    QVERIFY(!visibleOf(env.win.data(), "packExportProgressBar"));
    QVERIFY(!visibleOf(env.win.data(), "packExportCancelButton"));
    QVERIFY(visibleOf(env.win.data(), "packExportOtherTaskHint"));
    QVERIFY(!textOf(env.win.data(), "packExportStatusText").contains(QStringLiteral("读取实例目录")));
    QMetaObject::invokeMethod(env.win.data(), "cancelOperation");
    QMetaObject::invokeMethod(env.win.data(), "close");
    QTest::qWait(40);
    QCOMPARE(env.fake.cancelCalls, 0);
    QVERIFY(env.fake.busy());
    env.win.reset();
    QCoreApplication::processEvents();
    QCOMPARE(env.fake.cancelCalls, 0);

    // B 的读取完成 → 就绪；B 自己发起导出，并只由 B 自己取消/重试。
    env.fake.m_exportInfo = exportInfoMap(QStringLiteral("inst-1"));
    env.fake.m_exportItems = {
        exportDir("config", true),
        exportMod("alpha.jar", false, "modrinth", "pA", "vA"),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win2.data(), "packExportList"));
    QTRY_VERIFY(enabledOf(env.win2.data(), "packExportStartButton"));
    QVERIFY(invokeVariant(env.win2.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/b.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 2);
    QVERIFY(visibleOf(env.win2.data(), "packExportCancelButton"));
    QVERIFY(click(findDeep(env.win2.data(), "packExportCancelButton")));
    QCOMPARE(env.fake.cancelCalls, 1);
    QTRY_VERIFY(textOf(env.win2.data(), "packExportStatusText").contains(QStringLiteral("正在取消")));
    env.fake.finishExportCancelled();
    QTRY_COMPARE(textOf(env.win2.data(), "packExportStatusText"), QString("已取消，原始文件未改变。"));
    QTRY_VERIFY(enabledOf(env.win2.data(), "packExportStartButton"));
    QVERIFY(env.win2->property("exportedPath").toString().isEmpty());
    QVERIFY(invokeVariant(env.win2.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/b.7z"))));
    QTRY_COMPARE(env.fake.exportCalls, 3);
    env.fake.finishExport(QStringLiteral("/tmp/b.7z"));
    QTRY_COMPARE(textOf(env.win2.data(), "packExportStatusText"), QString("已导出：/tmp/b.7z"));
    QCOMPARE(env.win2->property("exportedPath").toString(), QString("/tmp/b.7z"));
}

void PackUiTests::compactSmallWindowLayouts()
{
    // ---- 导入面板：新建窗口最小尺寸时面板可用区域（约 524×340，父窗口另有页头与底栏） ----
    {
        PaneEnv env;
        QVERIFY2(env.load(), "PackImportPane 未加载");
        env.root->setProperty("width", 524);
        env.root->setProperty("height", 340);
        QTest::qWait(80);
        QObject *pane = env.pane;
        pane->setProperty("instanceName", QStringLiteral("小窗实例"));
        findDeep(env.root, "packSourceField")->setProperty("text", QStringLiteral("/tmp/adventure.7z"));
        QVERIFY(click(findDeep(env.root, "packInspectButton")));
        env.fake.m_preview = adventurePreview(); // 含 1 条警告
        env.fake.m_entries = adventureEntries();
        auto missing = importEntry("mods/missing.jar", "Missing Mod", true, true, false, 99);
        missing.platform = "curseforge";
        missing.projectId = "123456";
        missing.versionId = "7890123";
        missing.missing = true;
        missing.error = QStringLiteral("来源不可用：需要手动补齐文件。");
        env.fake.m_entries.append(missing);
        env.fake.reindex();
        env.fake.finishInspect();
        QTRY_VERIFY(visibleOf(env.root, "packImportButton"));
        QTest::qWait(100);
        const auto bottomOf = [&](QObject *root, const char *name) {
            auto *item = qobject_cast<QQuickItem *>(findDeep(root, name));
            return item ? item->mapToScene(QPointF(0, item->height())).y() : -1.0;
        };
        const double importBottom = bottomOf(env.root, "packImportButton");
        QVERIFY2(importBottom > 0 && importBottom <= 340.5,
                 qPrintable(QStringLiteral("导入按钮底部 %1 超出 340").arg(importBottom)));
        const double listBottom = bottomOf(env.root, "packEntryList");
        QVERIFY2(listBottom > 0 && listBottom <= 340.5,
                 qPrintable(QStringLiteral("列表底部 %1 超出 340").arg(listBottom)));
        auto *firstCheck = qobject_cast<QQuickItem *>(findDeep(env.root, "packEntryCheck-0"));
        QVERIFY(firstCheck && firstCheck->isVisible());
        QVERIFY(visibleOf(env.root, "packPreviewWarnings"));

        // 补齐后可导入；导入进行中收起预览卡并隐藏普通提示，取消按钮仍在窗内。
        QVERIFY(invokeTwoVariants(env.pane, "applyReplacement", QVariant(2),
                                  QVariant(QStringLiteral("file:///tmp/missing.jar"))));
        QTRY_VERIFY(enabledOf(env.root, "packImportButton"));
        QVERIFY(click(findDeep(env.root, "packImportButton")));
        QTRY_VERIFY(env.fake.busy());
        QTRY_VERIFY(!visibleOf(env.root, "packPreviewCard"));
        QTest::qWait(100);
        const double cancelBottom = bottomOf(env.root, "packCancelButton");
        QVERIFY2(cancelBottom > 0 && cancelBottom <= 340.5,
                 qPrintable(QStringLiteral("取消按钮底部 %1 超出 340").arg(cancelBottom)));
        QVERIFY(bottomOf(env.root, "packImportButton") <= 340.5);
        env.fake.finishImportSuccess(QStringLiteral("inst-small"));
        QTRY_VERIFY(!env.fake.busy());
        QCOMPARE(env.pane->property("importedInstanceId").toString(), QString("inst-small"));
    }
    // ---- 导出窗口：最小尺寸 560×520（小窗下表单紧凑、列表可滚动、底栏按钮可见） ----
    {
        ExportEnv env;
        QVERIFY2(env.create(), "PackExportWindow 未加载");
        env.win->setProperty("width", 560);
        env.win->setProperty("height", 520);
        env.show();
        QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
        env.fake.m_exportInfo = exportInfoMap();
        env.fake.m_exportItems = {
            exportDir("config", true), exportDir("logs", false),
            exportMod("alpha.jar", false), exportMod("beta.jar", false), exportMod("gamma.jar", true),
        };
        env.fake.reindex();
        env.fake.finishPrepare();
        QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
        QTest::qWait(100);
        const auto bottomOf = [&](const char *name) {
            auto *item = qobject_cast<QQuickItem *>(findDeep(env.win.data(), name));
            return item ? item->mapToScene(QPointF(0, item->height())).y() : -1.0;
        };
        const double startBottom = bottomOf("packExportStartButton");
        QVERIFY2(startBottom > 0 && startBottom <= 520.5,
                 qPrintable(QStringLiteral("导出按钮底部 %1 超出 520").arg(startBottom)));
        QVERIFY(bottomOf("packExportReloadButton") > 0 && bottomOf("packExportReloadButton") <= 520.5);
        const double listBottom = bottomOf("packExportList");
        QVERIFY2(listBottom > 0 && listBottom <= 520.5,
                 qPrintable(QStringLiteral("导出列表底部 %1 超出 520").arg(listBottom)));
        QVERIFY(visibleOf(env.win.data(), "packExportStaticHint"));
        QVERIFY(visibleOf(env.win.data(), "packExportHint"));
        // 小窗下底部主按钮仍可用（补全 ID 后）。
        QVERIFY(invokeVariant(env.win.data(), "exportTo", QVariant(QStringLiteral("file:///tmp/small.7z"))));
        QTRY_COMPARE(env.fake.exportCalls, 0); // 仍有未补全模组，受守卫拦截
    }
}

void PackUiTests::exportWaitsForOtherTaskAndReload()
{
    ExportEnv env;
    env.fake.externalBusy(true, QStringLiteral("另一个窗口正在读取整合包…"));
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    env.show();
    // 共享控制器正忙：先等待，不调用 prepareExport、不抢占。
    QTest::qWait(80);
    QCOMPARE(env.fake.prepareCalls.size(), 0);
    QVERIFY(env.fake.busy());
    // 其他任务结束后自动开始准备导出。
    env.fake.externalBusy(false);
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    QCOMPARE(env.fake.prepareCalls.first(), QString("inst-1"));
    QVERIFY(env.fake.busy());
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {};
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportEmptyHint"));
    QVERIFY(textOf(env.win.data(), "packExportEmptyHint").contains(QStringLiteral("没有可导出的内容")));
    QVERIFY(enabledOf(env.win.data(), "packExportStartButton"));
    QVERIFY(textOf(env.win.data(), "packExportHint").contains(QStringLiteral("没有可导出的文件")));

    // 「重新读取」重新调用 prepareExport，列表随之刷新。
    QVERIFY(click(findDeep(env.win.data(), "packExportReloadButton")));
    QTRY_COMPARE(env.fake.prepareCalls.size(), 2);
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {exportDir("config", true), exportMod("alpha.jar", true)};
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(findDeep(env.win.data(), "packExportCheck-1") != nullptr);
    QVERIFY(enabledOf(env.win.data(), "packExportStartButton"));
    QCOMPARE(textOf(env.win.data(), "packExportState-1"), QString("放入 data"));
}

// 导出树：扁平先序 + 层级缩进 + 可点击展开/折叠三角形 + 目录三态勾选 + 筛选不丢勾选。
void PackUiTests::exportTreeHierarchyTriStateAndFilter()
{
    ExportEnv env;
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    env.win->setProperty("width", 900);
    env.win->setProperty("height", 2300);
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {
        treePatch("patch-one.jar", QString(64, QLatin1Char('a'))),          // 0
        treeDir("config", 0, true),                                          // 1
        treeFile("config/options.txt", 1, true),                             // 2
        treeDir("logs", 0, false),                                           // 3
        treeFile("logs/latest.log", 1, false),                               // 4
        treeDir("mods", 0, false, true),                                     // 5 半选
        treeMod("mods/alpha.jar", 1, "manifest"),                            // 6 无来源
        treeMod("mods/beta.jar", 1, "bundle"),                               // 7 随包
        treeMod("mods/gamma.jar", 1, "manifest", "modrinth", "pG", "vG"),    // 8 仅写清单
        treeFile("mods/legacy.jar.disabled", 1, false),                      // 9
        treeDir("saves", 0, false),                                          // 10
        treeDir("saves/world", 1, false),                                    // 11
        treeFile("saves/world/level.dat", 2, false),                         // 12
        treeDir("mods/disabled-only", 1, false),                             // 13 mods 下只有禁用文件
        treeFile("mods/disabled-only/x.jar.disabled", 2, false),             // 14
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(findDeep(env.win.data(), "packExportCheck-12") != nullptr);
    QTest::qWait(60);
    QObject *win = env.win.data();

    // 层级缩进：子项比父项向右缩进，层级越深越靠右（每级约 16px）。
    const double xConfig = sceneXOf(win, "packExportCheck-1");
    const double xOptions = sceneXOf(win, "packExportCheck-2");
    const double xSaves = sceneXOf(win, "packExportCheck-10");
    const double xWorld = sceneXOf(win, "packExportCheck-11");
    const double xLevel = sceneXOf(win, "packExportCheck-12");
    QVERIFY2(xConfig > 0 && xOptions > xConfig + 8,
             qPrintable(QStringLiteral("config=%1 options=%2").arg(xConfig).arg(xOptions)));
    QVERIFY2(xWorld > xSaves + 8, qPrintable(QStringLiteral("saves=%1 world=%2").arg(xSaves).arg(xWorld)));
    QVERIFY2(xLevel > xWorld + 8, qPrintable(QStringLiteral("world=%1 level=%2").arg(xWorld).arg(xLevel)));

    // 三角形只在有子项的行显示：目录显示、叶子不显示。
    QVERIFY(visibleOf(win, "packExportExpand-1"));
    QVERIFY(visibleOf(win, "packExportExpand-5"));
    QVERIFY(visibleOf(win, "packExportExpand-10"));
    QVERIFY(!visibleOf(win, "packExportExpand-2"));
    QVERIFY(!visibleOf(win, "packExportExpand-0"));
    QVERIFY(!visibleOf(win, "packExportExpand-12"));

    // 三态显示：config 全选=Checked，logs/saves 未选=Unchecked，mods 半选=PartiallyChecked。
    QCOMPARE(checkStateOf(win, "packExportCheck-1"), int(Qt::Checked));
    QCOMPARE(checkStateOf(win, "packExportCheck-3"), int(Qt::Unchecked));
    QCOMPARE(checkStateOf(win, "packExportCheck-5"), int(Qt::PartiallyChecked));
    QCOMPARE(checkStateOf(win, "packExportCheck-10"), int(Qt::Unchecked));
    QCOMPARE(textOf(win, "packExportState-5"), QString("部分选择"));
    QCOMPARE(textOf(win, "packExportState-1"), QString("放入 data"));
    QCOMPARE(textOf(win, "packExportState-3"), QString("不导出"));

    // 实际点击「折叠」三角形：mods 子项隐藏，兄弟目录仍在；再点展开恢复。
    QVERIFY(shownOf(win, "packExportRow-7"));
    QVERIFY(click(findDeep(win, "packExportExpand-5")));
    QTRY_VERIFY(!shownOf(win, "packExportRow-7"));
    QVERIFY(!shownOf(win, "packExportRow-9"));
    QVERIFY(shownOf(win, "packExportRow-1"));
    QVERIFY(shownOf(win, "packExportRow-2"));
    QVERIFY(click(findDeep(win, "packExportExpand-5")));
    QTRY_VERIFY(shownOf(win, "packExportRow-7"));

    // 一键折叠/展开全部。
    QVERIFY(click(findDeep(win, "packExportCollapseAllButton")));
    QTRY_VERIFY(!shownOf(win, "packExportRow-2"));
    QTRY_VERIFY(!shownOf(win, "packExportRow-7"));
    QTRY_VERIFY(!shownOf(win, "packExportRow-12"));
    QVERIFY(shownOf(win, "packExportRow-1"));
    QVERIFY(shownOf(win, "packExportRow-5"));
    QVERIFY(shownOf(win, "packExportRow-10"));
    QVERIFY(click(findDeep(win, "packExportExpandAllButton")));
    QTRY_VERIFY(shownOf(win, "packExportRow-2"));
    QTRY_VERIFY(shownOf(win, "packExportRow-12"));

    // 初始：alpha 无来源 → 导出被守卫拦截；未知半选目录的状态。
    QVERIFY(!enabledOf(win, "packExportStartButton"));
    QVERIFY(textOf(win, "packExportHint").contains(QStringLiteral("1 个模组未放入 data 且来源 ID 不完整")));

    // 实际点击半选目录：mods 由「部分选择」→「全部随包」，子 JAR 随包；无来源模组随包无需 ID。
    QVERIFY(click(findDeep(win, "packExportCheck-5")));
    QTRY_COMPARE(env.fake.lastSelectExportIndex, 5);
    QCOMPARE(env.fake.lastSelectExportEnabled, true);
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-5"), int(Qt::Checked));
    QTRY_COMPARE(textOf(win, "packExportState-5"), QString("放入 data"));
    QTRY_COMPARE(textOf(win, "packExportState-6"), QString("放入 data"));
    QTRY_COMPARE(textOf(win, "packExportState-7"), QString("放入 data"));
    QTRY_COMPARE(textOf(win, "packExportState-9"), QString("不导出"));   // mods 减法：.disabled 不被整目录勾选带入
    QVERIFY(!env.fake.m_exportItems.at(9).selected);
    QVERIFY(enabledOf(win, "packExportStartButton"));
    QVERIFY(env.fake.m_exportItems.at(6).selected);
    QCOMPARE(env.fake.m_exportItems.at(6).mode, QString("bundle"));

    // 再点一次（Checked → Unchecked）：JAR 恢复仅写清单（无来源的 alpha 变回 ID 不完整），.disabled 排除。
    QVERIFY(click(findDeep(win, "packExportCheck-5")));
    QTRY_COMPARE(env.fake.lastSelectExportEnabled, false);
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-5"), int(Qt::Unchecked));
    QTRY_COMPARE(textOf(win, "packExportState-5"), QString("不导出"));
    QTRY_COMPARE(textOf(win, "packExportState-6"), QString("ID 不完整"));
    QTRY_COMPARE(textOf(win, "packExportState-7"), QString("ID 不完整"));
    QTRY_COMPARE(textOf(win, "packExportState-8"), QString("写入 mods.txt"));
    QTRY_COMPARE(textOf(win, "packExportState-9"), QString("不导出"));
    QTRY_COMPARE(textOf(win, "packExportState-5"), QString("不导出"));
    QVERIFY(!enabledOf(win, "packExportStartButton"));
    QVERIFY(textOf(win, "packExportHint").contains(QStringLiteral("2 个模组未放入 data 且来源 ID 不完整")));

    // 精准勾选单个模组：只 beta 随包后，父目录 mods 重新汇总为半选（部分选择）。
    QVERIFY(click(findDeep(win, "packExportCheck-7")));
    QTRY_COMPARE(textOf(win, "packExportState-7"), QString("放入 data"));
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-5"), int(Qt::PartiallyChecked));
    QTRY_COMPARE(textOf(win, "packExportState-5"), QString("部分选择"));
    QTRY_COMPARE(textOf(win, "packExportState-6"), QString("ID 不完整"));
    QTRY_COMPARE(textOf(win, "packExportState-8"), QString("写入 mods.txt"));

    // 目录未选→全选（saves 展开下）：三态由 Unchecked 到 Checked；再点回 Unchecked。
    QVERIFY(click(findDeep(win, "packExportCheck-10")));
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-10"), int(Qt::Checked));
    QTRY_COMPARE(textOf(win, "packExportState-12"), QString("放入 data"));
    QVERIFY(visibleOf(win, "packExportExpand-11"));
    QVERIFY(click(findDeep(win, "packExportCheck-10")));
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-10"), int(Qt::Unchecked));
    QTRY_COMPARE(textOf(win, "packExportState-12"), QString("不导出"));

    // 筛选：按相对路径/名称匹配（大小写不敏感），保留祖先目录作层级上下文；只改显示，不改勾选。
    QObject *filter = findDeep(win, "packExportFilterField");
    QVERIFY(filter);
    filter->setProperty("text", QStringLiteral("gamma"));
    QTRY_VERIFY(shownOf(win, "packExportRow-8"));
    QVERIFY(shownOf(win, "packExportRow-5"));      // 祖先目录保留
    QVERIFY(!shownOf(win, "packExportRow-7"));     // 未命中的兄弟隐藏
    QVERIFY(!shownOf(win, "packExportRow-1"));
    QVERIFY(!shownOf(win, "packExportRow-0"));
    QVERIFY(!shownOf(win, "packExportRow-12"));
    filter->setProperty("text", QStringLiteral("GAMMA"));   // 大小写不敏感
    QTRY_VERIFY(shownOf(win, "packExportRow-8"));
    filter->setProperty("text", QStringLiteral("world/level"));
    QTRY_VERIFY(shownOf(win, "packExportRow-12"));
    QVERIFY(shownOf(win, "packExportRow-11"));
    QVERIFY(shownOf(win, "packExportRow-10"));
    QVERIFY(!shownOf(win, "packExportRow-5"));
    filter->setProperty("text", QString());
    QTRY_VERIFY(shownOf(win, "packExportRow-1"));
    QVERIFY(shownOf(win, "packExportRow-7"));      // beta 仍为随包（筛选未改勾选）
    QCOMPARE(textOf(win, "packExportState-7"), QString("放入 data"));
    QCOMPARE(checkStateOf(win, "packExportCheck-5"), int(Qt::PartiallyChecked));

    // 折叠 mods 后筛选仍显示命中子项；清空筛选恢复折叠（子项再次隐藏），再展开恢复。
    QVERIFY(click(findDeep(win, "packExportExpand-5")));
    QTRY_VERIFY(!shownOf(win, "packExportRow-8"));
    filter->setProperty("text", QStringLiteral("gamma"));
    QTRY_VERIFY(shownOf(win, "packExportRow-8"));
    filter->setProperty("text", QString());
    QTRY_VERIFY(!shownOf(win, "packExportRow-8"));
    QVERIFY(shownOf(win, "packExportRow-5"));
    QVERIFY(click(findDeep(win, "packExportExpand-5")));
    QTRY_VERIFY(shownOf(win, "packExportRow-8"));

    // mods 子树里只有 .disabled 的目录：点击不会把禁用文件带入，三态保持未选（不被本地点击状态骗到）。
    QVERIFY(shownOf(win, "packExportRow-13"));
    QVERIFY(shownOf(win, "packExportRow-14"));
    QCOMPARE(checkStateOf(win, "packExportCheck-13"), int(Qt::Unchecked));
    QVERIFY(click(findDeep(win, "packExportCheck-13")));
    QTest::qWait(40);
    QCOMPARE(checkStateOf(win, "packExportCheck-13"), int(Qt::Unchecked));
    QCOMPARE(textOf(win, "packExportState-13"), QString("不导出"));
    QCOMPARE(textOf(win, "packExportState-14"), QString("不导出"));
}

// 模组显式状态（随包 / 仅写清单 / 排除）、无来源模组随包无需 ID、补丁分发确认与批量选择。
void PackUiTests::exportModModesPatchesAndBatch()
{
    ExportEnv env;
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    env.win->setProperty("width", 900);
    env.win->setProperty("height", 1600);
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {
        treePatch("patch-one.jar", QString(64, QLatin1Char('b'))),         // 0 补丁，默认不选
        treeDir("config", 0, true),                                         // 1
        treeFile("config/options.txt", 1, true),                            // 2
        treeDir("mods", 0, false),                                          // 3
        treeMod("mods/alpha.jar", 1, "manifest"),                           // 4 无来源
        treeMod("mods/beta.jar", 1, "manifest", "modrinth", "pB", "vB"),    // 5 仅写清单
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(findDeep(env.win.data(), "packExportMode-4") != nullptr);
    QTest::qWait(60);
    QObject *win = env.win.data();

    // 补丁：默认不选、独立行；有分发权确认说明；不显示内部 .lqj-patches 路径；不阻塞导出。
    QCOMPARE(textOf(win, "packExportState-0"), QString("不导出"));
    QVERIFY(!findDeep(win, "packExportCheck-0")->property("checked").toBool());
    QCOMPARE(textOf(win, "packExportTitle-0"), QString("patch-one.jar"));
    QVERIFY(shownOf(win, "packExportPatchNote-0"));
    QVERIFY(textOf(win, "packExportPatchNote-0").contains(QStringLiteral("补丁默认不选")));
    QVERIFY(textOf(win, "packExportPatchNote-0").contains(QStringLiteral("确认有权分发")));
    QVERIFY(textOf(win, "packExportPatchNote-0").contains(QStringLiteral("OptiFine")));
    QVERIFY(!shownOf(win, "packExportPath-0"));
    QVERIFY(!shownOf(win, "packExportItemHint-0"));
    QVERIFY(!enabledOf(win, "packExportStartButton"));
    QVERIFY(textOf(win, "packExportHint").contains(QStringLiteral("1 个模组未放入 data 且来源 ID 不完整")));
    QVERIFY(!textOf(win, "packExportHint").contains(QStringLiteral("补丁")));

    // 相对路径与「不重复写入清单」语义：模组显示所在相对路径；仅写清单提示不放入 data。
    QVERIFY(shownOf(win, "packExportPath-4"));
    QCOMPARE(textOf(win, "packExportPath-4"), QString("mods/alpha.jar"));
    QCOMPARE(textOf(win, "packExportPath-5"), QString("mods/beta.jar"));
    QVERIFY(textOf(win, "packExportItemHint-4").contains(QStringLiteral("仅写清单但来源 ID 不完整")));
    QVERIFY(textOf(win, "packExportItemHint-5").contains(QStringLiteral("仅写清单")));
    QVERIFY(textOf(win, "packExportItemHint-5").contains(QStringLiteral("不放入 data")));

    // 补丁实际勾选「确认可分发」：随包并显示已确认说明；取消勾选恢复。
    QVERIFY(click(findDeep(win, "packExportCheck-0")));
    QTRY_COMPARE(env.fake.lastSelectExportIndex, 0);
    QCOMPARE(env.fake.lastSelectExportEnabled, true);
    QTRY_COMPARE(textOf(win, "packExportState-0"), QString("放入 data"));
    QTRY_VERIFY(textOf(win, "packExportPatchNote-0").contains(QStringLiteral("已确认可分发")));
    QVERIFY(env.fake.m_exportItems.at(0).selected);
    QVERIFY(click(findDeep(win, "packExportCheck-0")));
    QTRY_COMPARE(textOf(win, "packExportState-0"), QString("不导出"));
    QTRY_VERIFY(textOf(win, "packExportPatchNote-0").contains(QStringLiteral("补丁默认不选")));

    // 模组显式状态：alpha 初始「仅写清单」→ 随包（无需来源 ID，ID 输入框隐藏）→ 排除（无需 ID）→ 仅写清单。
    QObject *modeAlpha = findDeep(win, "packExportMode-4");
    QVERIFY(modeAlpha);
    QCOMPARE(modeAlpha->property("currentIndex").toInt(), 1);
    QVERIFY(shownOf(win, "packExportProject-4"));
    QVERIFY(activateCombo(modeAlpha, 0));  // 随包
    QTRY_COMPARE(env.fake.setExportModeCalls, 1);
    QCOMPARE(env.fake.lastSetExportModeIndex, 4);
    QCOMPARE(env.fake.lastSetExportModeMode, QString("bundle"));
    QTRY_COMPARE(textOf(win, "packExportState-4"), QString("放入 data"));
    QTRY_VERIFY(!shownOf(win, "packExportProject-4"));
    QVERIFY(!shownOf(win, "packExportPlatform-4"));
    QVERIFY(enabledOf(win, "packExportStartButton"));   // 无来源模组随包后无需 ID
    QVERIFY(env.fake.m_exportItems.at(4).selected);
    QVERIFY(textOf(win, "packExportItemHint-4").contains(QStringLiteral("不写入 mods.txt")));
    QVERIFY(textOf(win, "packExportItemHint-4").contains(QStringLiteral("不写入 mods.txt")));
    QVERIFY(textOf(win, "packExportItemHint-4").contains(QStringLiteral("不会重复写入清单")));

    QVERIFY(activateCombo(modeAlpha, 2));  // 排除
    QTRY_COMPARE(env.fake.setExportModeCalls, 2);
    QCOMPARE(env.fake.lastSetExportModeMode, QString("exclude"));
    QTRY_COMPARE(textOf(win, "packExportState-4"), QString("不导出"));
    QVERIFY(enabledOf(win, "packExportStartButton"));   // 显式排除后无需 ID，也不阻止导出
    QVERIFY(!env.fake.m_exportItems.at(4).selected);
    QVERIFY(textOf(win, "packExportHint").contains(QStringLiteral("不导出：1 项")));
    QVERIFY(!textOf(win, "packExportHint").contains(QStringLiteral("ID 不完整")));

    QVERIFY(activateCombo(modeAlpha, 1));  // 仅写清单
    QTRY_COMPARE(env.fake.setExportModeCalls, 3);
    QCOMPARE(env.fake.lastSetExportModeMode, QString("manifest"));
    QTRY_COMPARE(textOf(win, "packExportState-4"), QString("ID 不完整"));
    QVERIFY(!enabledOf(win, "packExportStartButton"));
    QVERIFY(shownOf(win, "packExportProject-4"));

    // 切换状态不丢手填 ID：仅写清单下输入项目草稿，切到随包再切回，草稿与输入框都还在；提交后转为写入 mods.txt。
    auto *window = qobject_cast<QWindow *>(env.win.data());
    QVERIFY(window);
    QQuickItem *project4 = qobject_cast<QQuickItem *>(findDeep(win, "packExportProject-4"));
    QQuickItem *version4 = qobject_cast<QQuickItem *>(findDeep(win, "packExportVersion-4"));
    QVERIFY(project4 && version4);
    project4->forceActiveFocus();
    QTest::qWait(30);
    typeText(window, QStringLiteral("pAlpha"));
    QTRY_COMPARE(project4->property("text").toString(), QString("pAlpha"));
    // 折叠/展开与筛选只改显示、不重建委托：未提交草稿在多选刷新前一直保留。
    QVERIFY(click(findDeep(win, "packExportExpand-3")));
    QTRY_VERIFY(!shownOf(win, "packExportRow-4"));
    QCOMPARE(project4->property("text").toString(), QString("pAlpha"));
    QVERIFY(click(findDeep(win, "packExportExpand-3")));
    QTRY_VERIFY(shownOf(win, "packExportRow-4"));
    QCOMPARE(project4->property("text").toString(), QString("pAlpha"));
    QObject *filterField = findDeep(win, "packExportFilterField");
    QVERIFY(filterField);
    filterField->setProperty("text", QStringLiteral("alpha"));
    QTRY_VERIFY(!shownOf(win, "packExportRow-5"));
    QVERIFY(shownOf(win, "packExportRow-3"));
    filterField->setProperty("text", QString());
    QTRY_VERIFY(shownOf(win, "packExportRow-5"));
    QCOMPARE(project4->property("text").toString(), QString("pAlpha"));
    QVERIFY(activateCombo(modeAlpha, 0));
    QTRY_VERIFY(!shownOf(win, "packExportProject-4"));
    QVERIFY(activateCombo(modeAlpha, 1));
    QTRY_VERIFY(shownOf(win, "packExportProject-4"));
    QVERIFY2(findDeep(win, "packExportProject-4") == project4, "切换模组状态后 ID 行被重建");
    QCOMPARE(project4->property("text").toString(), QString("pAlpha"));
    findDeep(win, "packExportPlatform-4")->setProperty("currentIndex", 1); // modrinth
    version4->forceActiveFocus();
    QTest::qWait(40);
    typeText(window, QStringLiteral("vAlpha"));
    QTRY_COMPARE(version4->property("text").toString(), QString("vAlpha"));
    QVERIFY(QMetaObject::invokeMethod(version4, "editingFinished"));
    QTRY_COMPARE(textOf(win, "packExportState-4"), QString("写入 mods.txt"));
    QVERIFY(!env.fake.modIdCalls.isEmpty());
    QCOMPARE(env.fake.modIdCalls.last().index, 4);
    QCOMPARE(env.fake.modIdCalls.last().platform, QString("modrinth"));
    QCOMPARE(env.fake.modIdCalls.last().projectId, QString("pAlpha"));
    QCOMPARE(env.fake.modIdCalls.last().versionId, QString("vAlpha"));
    QVERIFY(enabledOf(win, "packExportStartButton"));
    QVERIFY(textOf(win, "packExportHint").contains(QStringLiteral("写入 mods.txt：2 个远程模组")));

    // 批量：全选走 selectAllExport(true)，不自动打包补丁；mods 目录整体随包。
    QVERIFY(click(findDeep(win, "packExportSelectAllButton")));
    QTRY_COMPARE(env.fake.selectAllExportCalls, 1);
    QCOMPARE(env.fake.lastSelectAllEnabled, true);
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-3"), int(Qt::Checked));
    QTRY_COMPARE(textOf(win, "packExportState-4"), QString("放入 data"));
    QTRY_COMPARE(textOf(win, "packExportState-5"), QString("放入 data"));
    QTRY_COMPARE(textOf(win, "packExportState-0"), QString("不导出"));   // 补丁不被全选自动打包
    QVERIFY(!env.fake.m_exportItems.at(0).selected);
    QVERIFY(textOf(win, "packExportPatchNote-0").contains(QStringLiteral("补丁默认不选")));
    QVERIFY(enabledOf(win, "packExportStartButton"));

    // 全不选走 selectAllExport(false)：JAR 回到仅写清单（保留来源 ID）、普通文件排除；已确认的补丁也被清空。
    QVERIFY(click(findDeep(win, "packExportCheck-0")));   // 先手动确认补丁
    QTRY_COMPARE(textOf(win, "packExportState-0"), QString("放入 data"));
    QVERIFY(click(findDeep(win, "packExportSelectNoneButton")));
    QTRY_COMPARE(env.fake.selectAllExportCalls, 2);
    QCOMPARE(env.fake.lastSelectAllEnabled, false);
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-3"), int(Qt::Unchecked));
    QTRY_COMPARE(textOf(win, "packExportState-4"), QString("写入 mods.txt"));
    QTRY_COMPARE(textOf(win, "packExportState-5"), QString("写入 mods.txt"));
    QTRY_COMPARE(textOf(win, "packExportState-0"), QString("不导出"));
    QVERIFY(!env.fake.m_exportItems.at(0).selected);
    QVERIFY(!env.fake.m_exportItems.at(4).selected);
    QCOMPARE(env.fake.m_exportItems.at(4).mode, QString("manifest"));
    QVERIFY(textOf(win, "packExportHint").contains(QStringLiteral("不导出：1 项")));
    QVERIFY(enabledOf(win, "packExportStartButton"));
}

// 小屏（560×520）+ 树形三态与折叠：列表可滚动、筛选与底栏留在窗内；紧凑模式隐藏描述输入。
void PackUiTests::exportTreeCompactLayout()
{
    ExportEnv env;
    QVERIFY2(env.create(), "PackExportWindow 未加载");
    env.win->setProperty("width", 560);
    env.win->setProperty("height", 520);
    env.show();
    QTRY_COMPARE(env.fake.prepareCalls.size(), 1);
    env.fake.m_exportInfo = exportInfoMap();
    env.fake.m_exportItems = {
        treeDir("mods", 0, false, true),
        treeMod("mods/alpha.jar", 1, "manifest"),
        treeMod("mods/beta.jar", 1, "bundle"),
    };
    env.fake.reindex();
    env.fake.finishPrepare();
    QTRY_VERIFY(visibleOf(env.win.data(), "packExportList"));
    QTRY_VERIFY(findDeep(env.win.data(), "packExportCheck-0") != nullptr);
    QTest::qWait(100);
    QObject *win = env.win.data();
    const auto bottomOf = [&](const char *name) {
        auto *item = qobject_cast<QQuickItem *>(findDeep(win, name));
        return item ? item->mapToScene(QPointF(0, item->height())).y() : -1.0;
    };
    const double startBottom = bottomOf("packExportStartButton");
    QVERIFY2(startBottom > 0 && startBottom <= 520.5,
             qPrintable(QStringLiteral("导出按钮底部 %1 超出 520").arg(startBottom)));
    QVERIFY(bottomOf("packExportReloadButton") > 0 && bottomOf("packExportReloadButton") <= 520.5);
    QVERIFY(bottomOf("packExportFilterField") > 0 && bottomOf("packExportFilterField") <= 520.5);
    const double listBottom = bottomOf("packExportList");
    QVERIFY2(listBottom > 0 && listBottom <= 520.5,
             qPrintable(QStringLiteral("导出列表底部 %1 超出 520").arg(listBottom)));
    QVERIFY(shownOf(win, "packExportStaticHint"));
    QVERIFY(shownOf(win, "packExportHint"));
    QVERIFY(shownOf(win, "packExportFilterField"));
    QVERIFY(!shownOf(win, "packExportDescription"));   // 紧凑模式隐藏描述输入，为列表与底栏让出空间

    // 小屏下三态（半选）与展开/折叠仍可实际点击。
    QCOMPARE(checkStateOf(win, "packExportCheck-0"), int(Qt::PartiallyChecked));
    QCOMPARE(textOf(win, "packExportState-0"), QString("部分选择"));
    QVERIFY(shownOf(win, "packExportExpand-0"));
    QVERIFY(shownOf(win, "packExportRow-1"));
    QVERIFY(click(findDeep(win, "packExportExpand-0")));
    QTRY_VERIFY(!shownOf(win, "packExportRow-1"));
    QVERIFY(shownOf(win, "packExportRow-0"));
    QVERIFY(click(findDeep(win, "packExportExpand-0")));
    QTRY_VERIFY(shownOf(win, "packExportRow-1"));
    QObject *filter = findDeep(win, "packExportFilterField");
    QVERIFY(filter);
    filter->setProperty("text", QStringLiteral("beta"));
    QTRY_VERIFY(!shownOf(win, "packExportRow-1"));
    QVERIFY(shownOf(win, "packExportRow-0"));
    filter->setProperty("text", QString());
    QTRY_VERIFY(shownOf(win, "packExportRow-1"));
    QVERIFY(click(findDeep(win, "packExportCheck-0")));
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-0"), int(Qt::Checked));
    QVERIFY(click(findDeep(win, "packExportCheck-0")));
    QTRY_COMPARE(checkStateOf(win, "packExportCheck-0"), int(Qt::Unchecked));
    QVERIFY(!enabledOf(win, "packExportStartButton"));  // alpha/beta 回到仅写清单且无来源 ID
}

} // namespace

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("laoqijun"));
    QCoreApplication::setApplicationName(QStringLiteral("tst_packui"));
    PackUiTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_packui.moc"
