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
        bool required = true;
        bool selected = false;
        bool local = false;
        bool missing = false;
        bool isMod = false;
        qint64 size = -1;

        QVariantMap map() const
        {
            return QVariantMap{
                {"index", index}, {"path", path}, {"title", title}, {"platform", platform},
                {"projectId", projectId}, {"versionId", versionId}, {"required", required},
                {"selected", selected}, {"local", local}, {"isMod", isMod}, {"missing", missing},
                {"error", error}, {"replacement", replacement}, {"size", size},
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

    Q_INVOKABLE void selectExport(int index, bool enabled)
    {
        ++selectExportCalls;
        lastSelectExportIndex = index;
        lastSelectExportEnabled = enabled;
        if (m_busy || index < 0 || index >= m_exportItems.size())
            return;
        if (m_exportItems[index].selected == enabled)
            return;
        m_exportItems[index].selected = enabled;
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
    void exportPrepareEditAndExport();
    void exportIdentifyGuardsCancelRetry();
    void exportKeepsManualIdsAcrossRefresh();
    void exportWindowsKeepOwnTasks();
    void exportWaitsForOtherTaskAndReload();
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
