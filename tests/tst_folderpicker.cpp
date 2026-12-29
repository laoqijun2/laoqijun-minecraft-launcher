// 目录选择器与三个入口的针对性真实测试：多主题选中对比、键盘/鼠标交互、特殊路径/隐藏目录/软链接、
// 按需加载与释放、目录回填不误触；隔离 HOME/XDG、offscreen、不读真实存档或凭据。
#include "theme.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QPalette>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariant>
#include <QWindow>

#include <algorithm>
#include <cmath>

namespace {

// ---------- 对象遍历 / 点击辅助（沿用 tst_qmlpages 的策略：Repeater/弹层委托可能不在 QObject 子树）----------
void collectDeep(QObject *object, QList<QObject *> &out, QSet<QObject *> &seen)
{
    if (!object || seen.contains(object)) return;
    seen.insert(object);
    out << object;
    if (auto *item = qobject_cast<QQuickItem *>(object)) {
        for (QQuickItem *child : item->childItems()) collectDeep(child, out, seen);
    }
    for (QObject *child : object->children()) collectDeep(child, out, seen);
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
        if (object->objectName() != name) continue;
        if (isAttached(object)) return object;
        if (!fallback) fallback = object;
    }
    return fallback;
}

QObject *findIn(QObject *primary, QObject *alternate, const QString &name)
{
    QObject *o = primary ? findDeep(primary, name) : nullptr;
    if (!o && alternate) o = findDeep(alternate, name);
    return o;
}

bool click(QObject *object)
{
    return object && QMetaObject::invokeMethod(object, "click");
}

QString textOf(QObject *root, const char *name)
{
    QObject *label = findDeep(root, QString::fromLatin1(name));
    return label ? label->property("text").toString() : QString("<missing ") + name + ">";
}

// 真实鼠标事件命中 QML 项中心：验证 MouseArea 的单击选中 / 双击进入路径。
bool clickItem(QObject *root, QObject *target, bool dbl = false)
{
    auto *window = qobject_cast<QWindow *>(root);
    auto *item = qobject_cast<QQuickItem *>(target);
    if (!window || !item || !item->isVisible() || !item->window()) return false;
    const QPointF scene = item->mapToScene(QPointF(item->width() / 2.0, item->height() / 2.0));
    if (dbl)
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, scene.toPoint());
    else
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, scene.toPoint());
    QTest::qWait(50);
    return true;
}

void watchEngine(QQmlApplicationEngine &engine)
{
    QObject::connect(&engine, &QQmlEngine::warnings, [](const QList<QQmlError> &warnings) {
        for (const QQmlError &w : warnings)
            qWarning("QML WARNING: %s", qPrintable(w.toString()));
    });
}

QObject *loadWindow(QQmlApplicationEngine &engine, const QByteArray &qml)
{
    engine.loadData(qml, QUrl("qrc:/test_wrapper.qml"));
    if (engine.rootObjects().isEmpty()) {
        qWarning("wrapper 加载失败");
        return nullptr;
    }
    QObject *win = engine.rootObjects().constFirst();
    QCoreApplication::processEvents();
    return win;
}

// ---------- 对比度（WCAG 相对亮度）----------
double channel(double v)
{
    return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

double luminance(const QColor &c)
{
    if (!c.isValid()) return -1.0;
    return 0.2126 * channel(c.redF()) + 0.7152 * channel(c.greenF()) + 0.0722 * channel(c.blueF());
}

double contrast(const QColor &a, const QColor &b)
{
    if (!a.isValid() || !b.isValid()) return 0.0;
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

void verifyContrast(const QColor &fg, const QColor &bg, double min, const QString &what)
{
    QVERIFY2(fg.isValid() && bg.isValid(), qPrintable(what + ": 颜色无效"));
    QVERIFY2(fg.alpha() == 255 && bg.alpha() == 255, qPrintable(what + ": 颜色非不透明"));
    const double ratio = contrast(fg, bg);
    QVERIFY2(ratio + 0.005 >= min,
             qPrintable(QString("%1: 对比度 %2 < %3（前景 %4，背景 %5）")
                            .arg(what).arg(ratio, 0, 'f', 2).arg(min, 0, 'f', 1)
                            .arg(fg.name(), bg.name())));
}

// ---------- 包装 QML：使用与三个入口相同的「Loader 按需加载、closed 后卸载」模式 ----------
QByteArray pickerWrapper()
{
    return QByteArray(R"QML(
import QtQuick
import org.kde.kirigami as Kirigami
Kirigami.ApplicationWindow {
    id: win
    visible: true
    width: 900
    height: 700
    property color themeBackground: Kirigami.Theme.backgroundColor
    property color themeText: Kirigami.Theme.textColor
    property color themeHighlight: Kirigami.Theme.highlightColor
    property color themeHighlightedText: Kirigami.Theme.highlightedTextColor
    property string pendingInitialPath: ""
    property string chosenPath: ""
    property int chosenCount: 0
    function openPicker(path) {
        pendingInitialPath = path
        if (pickerLoader.item && pickerLoader.item.opened)
            return
        pickerLoader.active = true
    }
    Loader {
        id: pickerLoader
        objectName: "testPickerLoader"
        active: false
        source: "qrc:/FolderPicker.qml"
        onLoaded: {
            item.initialPath = win.pendingInitialPath
            item.directoryChosen.connect(function(path) {
                win.chosenPath = path
                win.chosenCount = win.chosenCount + 1
            })
            item.open()
        }
        Connections {
            target: pickerLoader.item
            enabled: pickerLoader.item !== null
            function onClosed() { pickerLoader.active = false }
        }
    }
}
)QML");
}

QByteArray gameDirectoryWrapper()
{
    return QByteArray(R"QML(
import QtQuick
import org.kde.kirigami as Kirigami
Kirigami.ApplicationWindow {
    id: win
    visible: true
    width: 900
    height: 700
    property string stubDirPath: ""
    property int confirmCount: 0
    property string confirmPath: ""
    property int changeRequests: 0
    property bool requested: false
    property var directoryStub: gameDirectory
    QtObject {
        id: gameDirectory
        property string path: win.stubDirPath
        property string defaultPath: win.stubDirPath
        property bool busy: false
        property bool needsMigration: false
        property string error: ""
        function localPath(url) { return String(url) }
        function confirm(p) {
            win.confirmCount = win.confirmCount + 1
            win.confirmPath = p
        }
        function requestChange() { changeRequested() }
        signal changeRequested()
        signal directoryChanged()
    }
    Loader {
        id: dlgLoader
        objectName: "gameDirectoryLoader"
        active: false
        source: "qrc:/GameDirectoryDialog.qml"
        onLoaded: if (win.requested) item.open()
        Connections {
            target: dlgLoader.item
            enabled: dlgLoader.item !== null
            function onClosed() {
                if (dlgLoader.item && !dlgLoader.item.busy)
                    dlgLoader.active = false
            }
        }
    }
    Connections {
        target: gameDirectory
        function onChangeRequested() {
            win.changeRequests = win.changeRequests + 1
            win.requested = true
            dlgLoader.active = true
            if (dlgLoader.item)
                dlgLoader.item.open()
        }
    }
}
)QML");
}

QByteArray homeWrapper()
{
    return QByteArray(R"QML(
import QtQuick
import org.kde.kirigami as Kirigami
Kirigami.ApplicationWindow {
    id: win
    visible: true
    width: 960
    height: 720
    property string stubDirPath: ""
    property int confirmCount: 0
    property string confirmPath: ""
    property int changeRequests: 0
    property bool requested: false
    property string observedGamePath: instances.gamePath
    QtObject {
        id: instances
        signal currentInstanceChanged()
        property string gamePath: ""
        property string javaPath: ""
        property bool hasInstances: false
        property var model: []
        property int currentInstanceIndex: -1
        property int badgeLevel: 0
        property string badgeText: "等待检查"
        property bool checkLocked: false
        property bool checking: false
        property bool canCheck: true
        property bool canLaunch: false
        property bool ready: false
        property bool hasIssues: false
        property var issues: []
        property string launchState: ""
        property string launchDetail: ""
        property string launchFailureReason: ""
        property string launchLogExcerpt: ""
        property string launchPhaseText: ""
        property string launchSuggestion: ""
        property string reportVersion: ""
        property string reportLoaderText: ""
        property string reportJavaText: ""
        property string reportSummary: ""
        property string currentInstanceJavaText: ""
        property string currentInstanceJavaTip: ""
        property string currentInstanceVersionDirectory: ""
        property string currentInstanceId: ""
        property string identitySummary: ""
        property string statusText: ""
        property string diagnosticsText: ""
        property string diagnosticsCopyStatus: ""
        property string windowPreferenceText: ""
        property string windowPreferenceHint: ""
        property string latestRelease: ""
        property string latestSnapshot: ""
        property var versionChoices: []
        property string versionsError: ""
        property string sourcePath: ""
        function refreshVersions() {}
        function startCheck() {}
        function cancelCheck() {}
        function launch() {}
        function cancelLaunch() {}
        function chooseVersion(v) {}
        function selectInstance(id) {}
        function instanceIdAt(i) { return "" }
        function versionChoiceAt(i) { return "" }
        function openInstanceFolder() {}
        function copyDiagnosticsToClipboard() {}
        function reset() {}
    }
    // 与 Main.qml 一致：首页目录栏经目录控制器请求后，才按需加载并打开 GameDirectoryDialog。
    QtObject {
        id: gameDirectory
        property string path: win.stubDirPath
        property string defaultPath: win.stubDirPath
        property bool busy: false
        property bool needsMigration: false
        property string error: ""
        function localPath(url) { return String(url) }
        function confirm(p) {
            win.confirmCount = win.confirmCount + 1
            win.confirmPath = p
        }
        function requestChange() { changeRequested() }
        signal changeRequested()
        signal directoryChanged()
    }
    Loader {
        id: directoryLoader
        objectName: "gameDirectoryLoader"
        readonly property var controller: gameDirectory
        active: false
        source: "qrc:/GameDirectoryDialog.qml"
        readonly property var popup: item
        function releaseClosed() {
            if (popup && !popup.visible && !controller.busy)
                active = false
        }
        Connections {
            target: directoryLoader.popup
            enabled: directoryLoader.popup !== null
            function onClosed() { Qt.callLater(directoryLoader.releaseClosed) }
        }
    }
    Connections {
        target: gameDirectory
        function onChangeRequested() {
            win.changeRequests = win.changeRequests + 1
            win.requested = true
            directoryLoader.active = true
            if (directoryLoader.popup)
                directoryLoader.popup.open()
        }
    }
    Loader {
        id: pageLoader
        objectName: "homePageLoader"
        source: "qrc:/pages/HomePage.qml"
    }
}
)QML");
}

QByteArray importDialogWrapper()
{
    return QByteArray(R"QML(
import QtQuick
import org.kde.kirigami as Kirigami
Kirigami.ApplicationWindow {
    id: win
    visible: true
    width: 960
    height: 720
    property string observedSourcePath: importer.sourcePath
    property int previewCount: 0
    property string previewedSource: ""
    property var importerStub: importer
    QtObject {
        id: importer
        property string sourcePath: ""
        property bool importing: false
        property string error: ""
        property string resultText: ""
        property string statusText: ""
        property bool canceled: false
        property string previewVersion: ""
        property string targetName: ""
        property var items: []
        property int problemsLevel: 0
        property string problemsText: ""
        property bool previewReady: false
        property string progressText: ""
        property int progressTotal: 0
        property int progressCurrent: 0
        property bool imported: false
        property bool canImport: false
        property string selectedVersion: ""
        property var versions: []
        property string summary: ""
        function preview() {
            win.previewCount = win.previewCount + 1
            win.previewedSource = importer.sourcePath
        }
        function cancelImport() {}
        function startImport() {}
        function setItemSelected(a, b) {}
        function chooseVersion(v) {}
        function reset() {}
    }
    Loader {
        id: importDlgLoader
        objectName: "testImportDialogLoader"
        source: "qrc:/dialogs/ImportDialog.qml"
    }
}
)QML");
}

// ---------- 通用等待/查询 ----------
QObject *loaderItem(QObject *root, const QString &loaderName)
{
    QObject *loader = findDeep(root, loaderName);
    return loader ? loader->property("item").value<QObject *>() : nullptr;
}

QObject *waitOpened(QObject *root, const char *loaderName, int ms = 6000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QObject *loader = findDeep(root, QString::fromLatin1(loaderName));
        if (loader) {
            QObject *item = loader->property("item").value<QObject *>();
            if (item && item->property("opened").toBool()
                && !item->property("currentFolder").toString().isEmpty())
                return item;
        }
        QTest::qWait(25);
    }
    return nullptr;
}

bool waitLoaderEmpty(QObject *root, const char *loaderName, int ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QObject *loader = findDeep(root, QString::fromLatin1(loaderName));
        if (loader && !loader->property("active").toBool()
            && loader->property("item").value<QObject *>() == nullptr)
            return true;
        QTest::qWait(25);
    }
    return false;
}

QList<QObject *> visibleRows(QObject *win)
{
    QList<QObject *> rows;
    for (auto *o : deepObjects(win)) {
        if (!o->objectName().startsWith("folderPickerRow")) continue;
        auto *item = qobject_cast<QQuickItem *>(o);
        if (item && (!item->window() || !item->isVisible())) continue;
        rows << o;
    }
    std::sort(rows.begin(), rows.end(), [](QObject *a, QObject *b) {
        return a->property("index").toInt() < b->property("index").toInt();
    });
    return rows;
}

QObject *rowByName(QObject *win, const QString &fileName)
{
    for (auto *row : visibleRows(win)) {
        if (row->property("fileName").toString() == fileName) return row;
    }
    return nullptr;
}

QObject *waitRow(QObject *win, const QString &fileName, int ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        if (QObject *row = rowByName(win, fileName)) return row;
        QTest::qWait(25);
    }
    QStringList names;
    for (auto *row : visibleRows(win)) names << row->property("fileName").toString();
    QObject *loader = findDeep(win, "testPickerLoader");
    QObject *picker = loader ? loader->property("item").value<QObject *>() : nullptr;
    qWarning("waitRow(%s) 超时: currentFolder=%s rows=[%s]", qPrintable(fileName),
             picker ? qPrintable(picker->property("currentFolder").toString()) : "<no picker>",
             qPrintable(names.join(QStringLiteral(","))));
    return nullptr;
}

QObject *namedChild(QObject *win, QObject *row, const char *prefix)
{
    if (!row) return nullptr;
    return findDeep(win, QString::fromLatin1(prefix) + QString::number(row->property("index").toInt()));
}

bool openPicker(QObject *win, const QString &path)
{
    return QMetaObject::invokeMethod(win, "openPicker", Q_ARG(QVariant, path));
}

bool clickNamed(QObject *win, const char *name)
{
    return click(findDeep(win, QString::fromLatin1(name)));
}

QString readResource(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(file.readAll());
}

} // namespace

class FolderPickerTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void pickerLoadsOnDemandAndReleases();
    void pickerSelectionContrastLightAndDark();
    void pickerBrowsesSpecialPathsHiddenAndSymlinks();
    void pickerKeyboardMouseAndCancel();
    void pickerFitsSmallWindow();
    void gameDirectoryDialogPickerBackfill();
    void homePagePickerBackfill();
    void importDialogPickerBackfill();
    void pickerSourceConstraints();

private:
    QString fix(const char *rel) const
    {
        return m_fixture + QString::fromUtf8(rel);
    }

    QTemporaryDir m_temp;
    QString m_fixture;
};

void FolderPickerTests::initTestCase()
{
    QVERIFY(m_temp.isValid());
    m_fixture = m_temp.path() + "/fixture";
    QVERIFY(QDir().mkpath(fix("/.隐藏目录/.内部 隐藏")));
    QVERIFY(QDir().mkpath(fix("/plain")));
    QVERIFY(QDir().mkpath(fix("/中文 空格 目录/子目录 一")));
    QVERIFY(QDir().mkpath(fix("/sub 目录 #1%25/子目录 二")));
    QVERIFY(QDir().mkpath(fix("/hash#dir/内部 一")));
    QVERIFY(QDir().mkpath(fix("/hash#pct%dir/内部 #% 二")));
    QVERIFY(QFile::link(fix("/中文 空格 目录"), fix("/链接 到中文")));
    QVERIFY(QFile::link(fix("/hash#pct%dir"), fix("/link#pct%name")));
    QVERIFY(QFileInfo(fix("/链接 到中文")).isSymLink());
    QVERIFY(QFileInfo(fix("/link#pct%name")).isSymLink());
    QFile note(fix("/说明 文件 #%.txt"));
    QVERIFY(note.open(QIODevice::WriteOnly));
    note.write("fixture");
    note.close();
}

void FolderPickerTests::init()
{
    // 每个用例从浅色覆盖开始；用例内需要时再切换深色。隔离的 HOME/XDG 在 main() 里设置。
    kde_theme::applyAppearanceOverride("light");
}

void FolderPickerTests::pickerLoadsOnDemandAndReleases()
{
    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, pickerWrapper());
    QVERIFY(win);
    QObject *loader = findDeep(win, "testPickerLoader");
    QVERIFY(loader);
    QCOMPARE(loader->property("active").toBool(), false);
    QVERIFY(loader->property("item").value<QObject *>() == nullptr);
    QVERIFY2(!findDeep(win, "folderPicker"), "选择器应在打开前保持未实例化");
    QVERIFY2(!findDeep(win, "folderPickerModel"), "FolderListModel 不应在打开前存在");

    QVERIFY(openPicker(win, m_fixture));
    QObject *picker = waitOpened(win, "testPickerLoader");
    QVERIFY2(picker, "选择器应由 Loader 按需加载并打开");
    QCOMPARE(picker->property("objectName").toString(), QString("folderPicker"));
    QVERIFY(waitRow(win, "plain"));
    QVERIFY2(findDeep(win, "folderPickerModel"), "打开后应存在 FolderListModel");

    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY2(waitLoaderEmpty(win, "testPickerLoader"), "关闭后 Loader 应卸载并释放选择器");
    QCOMPARE(win->property("chosenCount").toInt(), 0);
    QVERIFY(!findDeep(win, "folderPicker"));
    QVERIFY(!findDeep(win, "folderPickerModel"));

    // 释放后可再次按需加载
    QVERIFY(openPicker(win, m_fixture));
    picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QVERIFY(waitRow(win, "plain"));
    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
}

void FolderPickerTests::pickerSelectionContrastLightAndDark()
{
    if (QStandardPaths::locate(QStandardPaths::GenericDataLocation, "color-schemes/BreezeLight.colors").isEmpty()
        || QStandardPaths::locate(QStandardPaths::GenericDataLocation, "color-schemes/BreezeDark.colors").isEmpty())
        QSKIP("Breeze 配色方案未安装，无法验证明暗主题对比");

    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, pickerWrapper());
    QVERIFY(win);
    QTRY_VERIFY(luminance(win->property("themeBackground").value<QColor>()) > 0.5);
    QVERIFY(openPicker(win, m_fixture));
    QObject *picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QObject *plain = waitRow(win, "plain");
    QVERIFY(plain);
    QVERIFY(clickItem(win, plain));
    QTRY_VERIFY(plain->property("selected").toBool());

    const auto verifySelected = [&](const QString &tag) {
        QObject *bgItem = findDeep(win, "folderPickerBackground");
        QVERIFY2(bgItem, qPrintable(tag + ": 缺少选择器背景"));
        if (!bgItem) return;
        const QColor dialogBg = bgItem->property("color").value<QColor>();
        const QColor selBg = picker->property("selectedBackgroundColor").value<QColor>();
        const QColor selFg = picker->property("selectedForegroundColor").value<QColor>();
        verifyContrast(selFg, selBg, 4.5, tag + " 选中前景/选中底色");
        QVERIFY2(picker->property("selectedContrast").toDouble() + 0.005 >= 4.5,
                 qPrintable(QString("%1: selectedContrast=%2").arg(tag).arg(picker->property("selectedContrast").toDouble())));
        QVERIFY2(picker->property("selectedOutlineWidth").toInt() >= 2, qPrintable(tag + ": 选中应有明显描边"));
        QObject *row = rowByName(win, "plain");
        QVERIFY2(row, qPrintable(tag + ": 选中行应可见"));
        if (!row) return;
        QVERIFY2(row->property("selected").toBool(), qPrintable(tag + ": plain 应为选中行"));
        const QColor rowBg = row->property("color").value<QColor>();
        verifyContrast(selFg, rowBg, 4.5, tag + " 选中行前景/行底色");
        QObject *nameLab = namedChild(win, row, "folderPickerName");
        QVERIFY2(nameLab, qPrintable(tag + ": 缺少行文字"));
        if (!nameLab) return;
        const QColor rowFg = nameLab->property("color").value<QColor>();
        verifyContrast(rowFg, rowBg, 4.5, tag + " 选中行文字/行底色");
        verifyContrast(rowFg, selBg, 4.5, tag + " 选中行文字/选中底色");
        QVERIFY2(nameLab->property("font").value<QFont>().bold(), qPrintable(tag + ": 选中行应加粗（非颜色线索）"));
        QObject *badge = namedChild(win, row, "folderPickerSelectedBadge");
        QVERIFY2(badge, qPrintable(tag + ": 缺少「已选」文字徽标"));
        if (!badge) return;
        QVERIFY2(badge->property("visible").toBool(), qPrintable(tag + ": 「已选」徽标应可见"));
        QCOMPARE(badge->property("text").toString(), QString("已选"));
        verifyContrast(badge->property("color").value<QColor>(), rowBg, 4.5, tag + " 「已选」徽标对比");

        // 未选中行：文字对对话框底色
        QObject *other = rowByName(win, "hash#dir");
        QVERIFY2(other, qPrintable(tag + ": 未选中行应可见"));
        if (!other) return;
        QVERIFY2(!other->property("selected").toBool(), qPrintable(tag + ": hash#dir 不应被选中"));
        QObject *otherLab = namedChild(win, other, "folderPickerName");
        QVERIFY(otherLab);
        if (!otherLab) return;
        verifyContrast(otherLab->property("color").value<QColor>(), dialogBg, 4.5, tag + " 未选中行文字/对话框底色");
        // 路径输入框：文字对输入底
        verifyContrast(picker->property("fieldForegroundColor").value<QColor>(),
                       picker->property("fieldBackgroundColor").value<QColor>(),
                       4.5, tag + " 路径输入文字/输入底");
    };

    verifySelected("light");
    const QColor lightBg = win->property("themeBackground").value<QColor>();
    QVERIFY2(luminance(lightBg) > 0.5, qPrintable(QString("浅色主题背景亮度异常: %1").arg(luminance(lightBg))));

    kde_theme::applyAppearanceOverride("dark");
    QTRY_VERIFY(luminance(win->property("themeBackground").value<QColor>()) < 0.35);
    QTRY_VERIFY(picker->property("selectedContrast").toDouble() + 0.005 >= 4.5);
    QTest::qWait(150);
    verifySelected("dark");
    QVERIFY2(luminance(win->property("themeBackground").value<QColor>()) < 0.35,
             qPrintable(QString("深色主题背景亮度异常: %1").arg(luminance(win->property("themeBackground").value<QColor>()))));

    kde_theme::applyAppearanceOverride("light");
    QTRY_VERIFY(luminance(win->property("themeBackground").value<QColor>()) > 0.5);
    QTest::qWait(150);
    verifySelected("light-again");
    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
}

void FolderPickerTests::pickerBrowsesSpecialPathsHiddenAndSymlinks()
{
    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, pickerWrapper());
    QVERIFY(win);
    QVERIFY(openPicker(win, m_fixture));
    QObject *picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);

    const QStringList expected = {QString::fromUtf8(".隐藏目录"), QString("plain"), QString("hash#dir"),
                                  QString("hash#pct%dir"), QString("link#pct%name"),
                                  QString::fromUtf8("sub 目录 #1%25"), QString::fromUtf8("中文 空格 目录"),
                                  QString::fromUtf8("链接 到中文")};
    for (const QString &name : expected)
        QVERIFY2(waitRow(win, name), qPrintable("目录列表缺少: " + name));
    QTRY_COMPARE(visibleRows(win).size(), expected.size());

    // 隐藏目录仍显示，并有「隐藏」文字标记
    QObject *hiddenRow = rowByName(win, QString::fromUtf8(".隐藏目录"));
    QVERIFY(hiddenRow);
    QObject *hiddenBadge = namedChild(win, hiddenRow, "folderPickerHiddenBadge");
    QVERIFY(hiddenBadge);
    QVERIFY(hiddenBadge->property("visible").toBool());
    QCOMPARE(hiddenBadge->property("text").toString(), QString::fromUtf8("隐藏"));
    QVERIFY(!namedChild(win, rowByName(win, "plain"), "folderPickerHiddenBadge")->property("visible").toBool());

    const auto doubleClickAndCheck = [&](const QString &rowName, const QString &expectedFolder, const QString &childRow) {
        QObject *row = waitRow(win, rowName);
        if (!row) {
            qWarning("找不到行: %s", qPrintable(rowName));
            return false;
        }
        if (!clickItem(win, row, true)) return false;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000 && picker->property("currentFolder").toString() != expectedFolder)
            QTest::qWait(25);
        if (picker->property("currentFolder").toString() != expectedFolder) {
            qWarning("双击进入 %s 失败，当前=%s 期望=%s", qPrintable(rowName),
                     qPrintable(picker->property("currentFolder").toString()), qPrintable(expectedFolder));
            return false;
        }
        QObject *child = waitRow(win, childRow);
        if (!child) {
            qWarning("进入 %s 后未列出 %s", qPrintable(expectedFolder), qPrintable(childRow));
            return false;
        }
        return true;
    };

    // 中文 + 空格
    QVERIFY(doubleClickAndCheck(QString::fromUtf8("中文 空格 目录"), fix("/中文 空格 目录"), QString::fromUtf8("子目录 一")));
    QVERIFY(clickNamed(win, "folderPickerUpButton"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 隐藏目录
    QVERIFY(doubleClickAndCheck(QString::fromUtf8(".隐藏目录"), fix("/.隐藏目录"), QString::fromUtf8(".内部 隐藏")));
    QVERIFY(clickNamed(win, "folderPickerUpButton"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 含 # 与 % 的目录
    QVERIFY(doubleClickAndCheck("hash#pct%dir", fix("/hash#pct%dir"), QString::fromUtf8("内部 #% 二")));
    QVERIFY(clickNamed(win, "folderPickerUpButton"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 软链接（目标含中文空格）：按链接逻辑路径浏览，上级返回逻辑父目录
    QVERIFY(doubleClickAndCheck(QString::fromUtf8("链接 到中文"), fix("/链接 到中文"), QString::fromUtf8("子目录 一")));
    QVERIFY(clickNamed(win, "folderPickerUpButton"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 软链接（名称含 # 与 %）
    QVERIFY(doubleClickAndCheck("link#pct%name", fix("/link#pct%name"), QString::fromUtf8("内部 #% 二")));
    QVERIFY(clickNamed(win, "folderPickerUpButton"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 路径输入：含 # % 的路径，Enter/转到 后进入
    QObject *field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/sub 目录 #1%25"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/sub 目录 #1%25"));
    QVERIFY(waitRow(win, QString::fromUtf8("子目录 二")));
    QCOMPARE(picker->property("selectedPath").toString(), QString());

    // 不存在的路径：报错、不改当前目录、输入框回退
    field->setProperty("text", fix("/不存在 #% 目录"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_VERIFY(picker->property("errorText").toString().contains(QString::fromUtf8("无法打开目录")));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/sub 目录 #1%25"));
    QCOMPARE(field->property("text").toString(), fix("/sub 目录 #1%25"));
    QVERIFY(waitRow(win, QString::fromUtf8("子目录 二")));
    QVERIFY(findDeep(win, "folderPickerError")->property("visible").toBool());

    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));

    // 起点是文件 / 不存在路径时，回退到最近的存在的父目录
    QVERIFY(openPicker(win, fix("/说明 文件 #%.txt")));
    picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));
    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));

    // 带 .. 的初始路径先规范化，再打开
    QVERIFY(openPicker(win, fix("/plain/../hash#dir")));
    picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/hash#dir"));
    QVERIFY(waitRow(win, QString::fromUtf8("内部 一")));
    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
}

void FolderPickerTests::pickerKeyboardMouseAndCancel()
{
    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, pickerWrapper());
    QVERIFY(win);
    auto *window = qobject_cast<QWindow *>(win);
    QVERIFY(window);
    QVERIFY(openPicker(win, m_fixture));
    QObject *picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QVERIFY(waitRow(win, "plain"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);

    // 键盘：方向键选中、Enter 进入所选目录、Left 返回上级
    window->requestActivate();
    QTest::qWait(80);
    QCOMPARE(picker->property("selectedIndex").toInt(), -1);
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(picker->property("selectedIndex").toInt(), 0);
    const QString firstSelected = picker->property("selectedPath").toString();
    QVERIFY2(firstSelected.startsWith(m_fixture + "/"), qPrintable("selectedPath=" + firstSelected));
    QTest::keyClick(window, Qt::Key_Down);
    QTRY_COMPARE(picker->property("selectedIndex").toInt(), 1);
    QVERIFY(picker->property("selectedPath").toString() != firstSelected);
    QTest::keyClick(window, Qt::Key_Up);
    QTRY_COMPARE(picker->property("selectedIndex").toInt(), 0);
    QCOMPARE(picker->property("selectedPath").toString(), firstSelected);
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(picker->property("currentFolder").toString(), firstSelected);
    QTest::keyClick(window, Qt::Key_Left);
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 鼠标单击选中、Enter 进入
    QObject *plain = waitRow(win, "plain");
    QVERIFY(plain);
    QVERIFY(clickItem(win, plain));
    QTRY_COMPARE(picker->property("selectedPath").toString(), fix("/plain"));
    QTRY_VERIFY(plain->property("selected").toBool());
    QTest::keyClick(window, Qt::Key_Return);
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/plain"));
    QVERIFY(clickNamed(win, "folderPickerUpButton"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), m_fixture);
    QVERIFY(waitRow(win, "plain"));

    // 取消：不触发选择、不改调用方
    QVERIFY(clickNamed(win, "folderPickerCancelButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
    QCOMPARE(win->property("chosenCount").toInt(), 0);
    QVERIFY(!findDeep(win, "folderPicker"));

    // 焦点在列表且没有选中项时，Enter 不应误触确认
    QVERIFY(openPicker(win, m_fixture));
    picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QVERIFY(waitRow(win, "plain"));
    window->requestActivate();
    QTest::qWait(80);
    QCOMPARE(picker->property("selectedIndex").toInt(), -1);
    QTest::keyClick(window, Qt::Key_Return);
    QTest::qWait(180);
    QVERIFY2(picker->property("opened").toBool(), "未选中时 Enter 不应关闭选择器");
    QCOMPARE(win->property("chosenCount").toInt(), 0);

    // 未选中任何行时确认，选择当前目录
    QVERIFY(clickNamed(win, "folderPickerConfirmButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
    QCOMPARE(win->property("chosenCount").toInt(), 1);
    QCOMPARE(win->property("chosenPath").toString(), m_fixture);

    // 选中行后确认，回填所选目录（普通单击选中 + 按钮确认）
    QVERIFY(openPicker(win, m_fixture));
    picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QObject *plain2 = waitRow(win, "plain");
    if (!plain2) {
        QStringList names;
        for (auto *row : visibleRows(win)) names << row->property("fileName").toString();
        qWarning("plain2 缺失: currentFolder=%s rows=[%s] opened=%d", qPrintable(picker->property("currentFolder").toString()),
                 qPrintable(names.join(QStringLiteral(","))), picker->property("opened").toBool());
    }
    QVERIFY(plain2);
    QVERIFY(clickItem(win, plain2));
    QTRY_COMPARE(picker->property("selectedPath").toString(), fix("/plain"));
    QTRY_VERIFY(plain2->property("selected").toBool());
    QVERIFY(clickNamed(win, "folderPickerConfirmButton"));
    QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
    QCOMPARE(win->property("chosenCount").toInt(), 2);
    QCOMPARE(win->property("chosenPath").toString(), fix("/plain"));

    // Esc 取消：不触发选择
    QVERIFY(openPicker(win, m_fixture));
    picker = waitOpened(win, "testPickerLoader");
    QVERIFY(picker);
    QVERIFY(waitRow(win, "plain"));
    QTest::keyClick(window, Qt::Key_Escape);
    QVERIFY2(waitLoaderEmpty(win, "testPickerLoader"), "Esc 应关闭并释放选择器");
    QCOMPARE(win->property("chosenCount").toInt(), 2);
}

void FolderPickerTests::pickerFitsSmallWindow()
{
    for (const QSize &size : {QSize(760, 560), QSize(640, 480)}) {
        QQmlApplicationEngine engine;
        watchEngine(engine);
        QObject *win = loadWindow(engine, pickerWrapper());
        QVERIFY(win);
        win->setProperty("width", size.width());
        win->setProperty("height", size.height());
        QTest::qWait(100);
        QVERIFY(openPicker(win, m_fixture));
        QObject *picker = waitOpened(win, "testPickerLoader");
        QVERIFY2(picker, qPrintable(QString("%1x%2 下选择器未能打开").arg(size.width()).arg(size.height())));
        QVERIFY(waitRow(win, "plain"));
        QTest::qWait(100);

        const double w = picker->property("width").toDouble();
        const double h = picker->property("height").toDouble();
        const double x = picker->property("x").toDouble();
        const double y = picker->property("y").toDouble();
        QVERIFY2(w > 200 && h > 200, qPrintable(QString("弹窗过小: %1x%2").arg(w).arg(h)));
        QVERIFY2(w <= size.width() && h <= size.height(),
                 qPrintable(QString("弹窗超出窗口: %1x%2 > %3x%4").arg(w).arg(h).arg(size.width()).arg(size.height())));
        QVERIFY2(x >= -0.5 && y >= -0.5, qPrintable(QString("弹窗位置越界: %1,%2").arg(x).arg(y)));
        QVERIFY2(x + w <= size.width() + 0.5 && y + h <= size.height() + 0.5,
                 qPrintable(QString("弹窗底部越界: x=%1 w=%2 y=%3 h=%4").arg(x).arg(w).arg(y).arg(h)));

        for (const char *name : {"folderPickerPathField", "folderPickerGoButton", "folderPickerUpButton",
                                 "folderPickerList", "folderPickerCancelButton", "folderPickerConfirmButton"}) {
            QObject *o = findDeep(win, QString::fromLatin1(name));
            QVERIFY2(o, name);
            auto *item = qobject_cast<QQuickItem *>(o);
            QVERIFY2(item && item->isVisible() && item->width() > 0 && item->height() > 0, name);
            const QPointF tl = item->mapToScene(QPointF(0, 0));
            QVERIFY2(tl.x() >= -0.5 && tl.y() >= -0.5, name);
            QVERIFY2(tl.x() + item->width() <= size.width() + 0.5,
                     qPrintable(QString("%1 在 %2x%3 下右侧越界: right=%4").arg(name).arg(size.width()).arg(size.height()).arg(tl.x() + item->width())));
            QVERIFY2(tl.y() + item->height() <= size.height() + 0.5,
                     qPrintable(QString("%1 在 %2x%3 下底部越界: bottom=%4").arg(name).arg(size.width()).arg(size.height()).arg(tl.y() + item->height())));
        }

        // 小窗口下仍可点击选中并确认
        QObject *plain = waitRow(win, "plain");
        QVERIFY(plain);
        QVERIFY(clickItem(win, plain));
        QTRY_VERIFY(plain->property("selected").toBool());
        QVERIFY(clickNamed(win, "folderPickerConfirmButton"));
        QVERIFY(waitLoaderEmpty(win, "testPickerLoader"));
        QCOMPARE(win->property("chosenPath").toString(), fix("/plain"));
    }
}

void FolderPickerTests::gameDirectoryDialogPickerBackfill()
{
    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, gameDirectoryWrapper());
    QVERIFY(win);
    win->setProperty("stubDirPath", fix("/plain"));
    QTest::qWait(80);
    // 与 Main.qml 一致：目录对话框本身也按需加载，requestChange 之后才创建并打开
    QVERIFY2(loaderItem(win, "gameDirectoryLoader") == nullptr, "请求前不应加载目录对话框");
    QVERIFY2(!findDeep(win, "folderPicker"), "请求前不应实例化选择器");

    QObject *stub = win->property("directoryStub").value<QObject *>();
    QVERIFY(stub);
    QVERIFY(QMetaObject::invokeMethod(stub, "requestChange"));
    QObject *dlg = nullptr;
    QElapsedTimer dlgTimer;
    dlgTimer.start();
    while (dlgTimer.elapsed() < 5000 && !(dlg = loaderItem(win, "gameDirectoryLoader")))
        QTest::qWait(25);
    QVERIFY2(dlg, "GameDirectoryDialog.qml 应由 Loader 按需加载");
    QCOMPARE(dlg->property("objectName").toString(), QString("gameDirectoryDialog"));
    QTRY_VERIFY(dlg->property("opened").toBool());
    QObject *target = findDeep(win, "gameDirectoryTarget");
    QVERIFY(target);
    QTRY_COMPARE(target->property("text").toString(), fix("/plain"));

    QObject *loader = findIn(win, dlg, "gameDirectoryPickerLoader");
    QVERIFY2(loader, "GameDirectoryDialog 应使用按需 Loader 承载 FolderPicker");
    QCOMPARE(loader->property("active").toBool(), false);
    QVERIFY(loader->property("item").value<QObject *>() == nullptr);
    QVERIFY2(!findDeep(win, "folderPicker"), "打开目录对话框后、点浏览前不应实例化选择器");

    // 点「浏览…」才加载；选择后只回填目标路径，不触发确认/归并
    QObject *browse = findIn(win, dlg, "gameDirectoryBrowseButton");
    QVERIFY2(browse, "浏览按钮应可定位");
    QVERIFY(click(browse));
    QObject *picker = nullptr;
    QTRY_VERIFY((picker = loader->property("item").value<QObject *>()) != nullptr);
    QTRY_VERIFY(picker->property("opened").toBool());
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/plain"));
    QTRY_VERIFY(findDeep(win, "folderPickerEmpty") && findDeep(win, "folderPickerEmpty")->property("visible").toBool());
    QCOMPARE(win->property("confirmCount").toInt(), 0);

    QObject *field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/hash#pct%dir"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/hash#pct%dir"));
    QObject *confirmPicker = findDeep(win, "folderPickerConfirmButton");
    QVERIFY(confirmPicker);
    QVERIFY(click(confirmPicker));
    QVERIFY(waitLoaderEmpty(win, "gameDirectoryPickerLoader"));
    QTRY_COMPARE(target->property("text").toString(), fix("/hash#pct%dir"));
    QCOMPARE(win->property("confirmCount").toInt(), 0);
    QVERIFY(dlg->property("opened").toBool());
    QVERIFY(!findDeep(win, "folderPicker"));

    // 再次浏览后取消：目标路径保持不变、不确认
    QVERIFY(click(browse));
    QTRY_VERIFY((picker = loader->property("item").value<QObject *>()) != nullptr);
    QTRY_VERIFY(picker->property("opened").toBool());
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/hash#pct%dir"));
    field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/中文 空格 目录"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/中文 空格 目录"));
    QObject *cancelPicker = findDeep(win, "folderPickerCancelButton");
    QVERIFY(cancelPicker);
    QVERIFY(click(cancelPicker));
    QVERIFY(waitLoaderEmpty(win, "gameDirectoryPickerLoader"));
    QCOMPARE(target->property("text").toString(), fix("/hash#pct%dir"));
    QCOMPARE(win->property("confirmCount").toInt(), 0);

    // 取消对话框也不触发确认；与 Main.qml 的释放策略一致，关闭后目录对话框卸载
    QObject *cancelDialog = findIn(win, dlg, "cancelGameDirectory");
    QVERIFY(cancelDialog);
    QVERIFY(click(cancelDialog));
    QTRY_VERIFY(loaderItem(win, "gameDirectoryLoader") == nullptr);
    QCOMPARE(win->property("confirmCount").toInt(), 0);
}

void FolderPickerTests::homePagePickerBackfill()
{
    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, homeWrapper());
    QVERIFY(win);
    win->setProperty("stubDirPath", fix("/plain"));
    QObject *page = nullptr;
    QTRY_VERIFY((page = findDeep(win, "page-home")) != nullptr);

    // 当前首页真实入口：Shared.GameDirectoryBar 的更改目录按钮，经目录控制器请求；
    // 首页本身不再直接承载选择器，也不存在首页手动 Java 文件选择路径。
    QObject *change = findIn(win, page, "changeGameDirectory");
    QVERIFY2(change, "首页目录栏应提供 changeGameDirectory 按钮");
    QVERIFY2(change->property("enabled").toBool(), "有可用目录时更改目录按钮应可用");
    QCOMPARE(textOf(win, "managedGamePath"), fix("/plain"));
    QVERIFY2(!findDeep(win, "folderPicker"), "首页加载后不应实例化选择器");
    QVERIFY2(loaderItem(win, "gameDirectoryLoader") == nullptr, "请求前不应加载目录对话框");
    QCOMPARE(win->property("changeRequests").toInt(), 0);

    // 点击真实入口：控制器收到请求后，目录对话框才按需加载并打开。
    QVERIFY(click(change));
    QTRY_COMPARE(win->property("changeRequests").toInt(), 1);
    QObject *dlg = nullptr;
    QElapsedTimer dlgTimer;
    dlgTimer.start();
    while (dlgTimer.elapsed() < 5000 && !(dlg = loaderItem(win, "gameDirectoryLoader")))
        QTest::qWait(25);
    QVERIFY2(dlg, "GameDirectoryDialog.qml 应由 Loader 按需加载");
    QCOMPARE(dlg->property("objectName").toString(), QString("gameDirectoryDialog"));
    QTRY_VERIFY(dlg->property("opened").toBool());
    QObject *target = findDeep(win, "gameDirectoryTarget");
    QVERIFY(target);
    QTRY_COMPARE(target->property("text").toString(), fix("/plain"));
    QObject *loader = findIn(win, dlg, "gameDirectoryPickerLoader");
    QVERIFY2(loader, "GameDirectoryDialog 应使用按需 Loader 承载 FolderPicker");
    QCOMPARE(loader->property("active").toBool(), false);
    QVERIFY(loader->property("item").value<QObject *>() == nullptr);
    QVERIFY2(!findDeep(win, "folderPicker"), "打开目录对话框后、点浏览前不应实例化选择器");

    // 点「浏览…」才加载；选择后只回填目标路径，不确认、不改变首页已托管目录。
    QObject *browse = findIn(win, dlg, "gameDirectoryBrowseButton");
    QVERIFY2(browse, "浏览按钮应可定位");
    QVERIFY(click(browse));
    QObject *picker = nullptr;
    QTRY_VERIFY((picker = loader->property("item").value<QObject *>()) != nullptr);
    QTRY_VERIFY(picker->property("opened").toBool());
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/plain"));
    QVERIFY2(dlg->property("opened").toBool(), "选择器打开时目录对话框保持打开");
    QCOMPARE(win->property("confirmCount").toInt(), 0);
    QCOMPARE(win->property("changeRequests").toInt(), 1);

    QObject *field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/中文 空格 目录"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/中文 空格 目录"));
    QObject *confirm = findDeep(win, "folderPickerConfirmButton");
    QVERIFY(confirm);
    QVERIFY(click(confirm));
    QVERIFY(waitLoaderEmpty(win, "gameDirectoryPickerLoader"));
    QTRY_COMPARE(target->property("text").toString(), fix("/中文 空格 目录"));
    QCOMPARE(win->property("confirmCount").toInt(), 0);
    QCOMPARE(textOf(win, "managedGamePath"), fix("/plain"));
    QCOMPARE(win->property("observedGamePath").toString(), QString());
    QVERIFY(dlg->property("opened").toBool());
    QVERIFY(!findDeep(win, "folderPicker"));

    // 再次浏览后取消：目标路径与首页目录均保持不变、不确认；选择器按需释放。
    QVERIFY(click(browse));
    QTRY_VERIFY((picker = loader->property("item").value<QObject *>()) != nullptr);
    QTRY_VERIFY(picker->property("opened").toBool());
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/中文 空格 目录"));
    field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/hash#pct%dir"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/hash#pct%dir"));
    QObject *cancelPicker = findDeep(win, "folderPickerCancelButton");
    QVERIFY(cancelPicker);
    QVERIFY(click(cancelPicker));
    QVERIFY(waitLoaderEmpty(win, "gameDirectoryPickerLoader"));
    QCOMPARE(target->property("text").toString(), fix("/中文 空格 目录"));
    QCOMPARE(win->property("confirmCount").toInt(), 0);
    QCOMPARE(textOf(win, "managedGamePath"), fix("/plain"));
    QVERIFY(dlg->property("opened").toBool());
    QVERIFY(!findDeep(win, "folderPicker"));

    // 取消目录对话框：不确认、首页目录不变，对话框与选择器均卸载。
    QObject *cancelDialog = findIn(win, dlg, "cancelGameDirectory");
    QVERIFY(cancelDialog);
    QVERIFY(click(cancelDialog));
    QTRY_VERIFY(loaderItem(win, "gameDirectoryLoader") == nullptr);
    QCOMPARE(win->property("confirmCount").toInt(), 0);
    QCOMPARE(win->property("confirmPath").toString(), QString());
    QCOMPARE(textOf(win, "managedGamePath"), fix("/plain"));
    QVERIFY(!findDeep(win, "folderPicker"));

    // 释放后可再次走同一首页入口按需加载，取消后再次释放。
    QObject *changeAgain = findIn(win, page, "changeGameDirectory");
    QVERIFY(changeAgain);
    QVERIFY(click(changeAgain));
    QTRY_COMPARE(win->property("changeRequests").toInt(), 2);
    dlg = nullptr;
    QElapsedTimer reopenTimer;
    reopenTimer.start();
    while (reopenTimer.elapsed() < 5000 && !(dlg = loaderItem(win, "gameDirectoryLoader")))
        QTest::qWait(25);
    QVERIFY2(dlg, "再次请求时目录对话框应重新按需加载");
    QTRY_VERIFY(dlg->property("opened").toBool());
    QCOMPARE(dlg->property("objectName").toString(), QString("gameDirectoryDialog"));
    QVERIFY2(!findDeep(win, "folderPicker"), "重新打开目录对话框不应预加载选择器");
    QObject *browseAgain = findIn(win, dlg, "gameDirectoryBrowseButton");
    QVERIFY(browseAgain);
    QVERIFY(click(browseAgain));
    QObject *loaderAgain = findIn(win, dlg, "gameDirectoryPickerLoader");
    QVERIFY(loaderAgain);
    QTRY_VERIFY(loaderAgain->property("item").value<QObject *>() != nullptr);
    picker = loaderAgain->property("item").value<QObject *>();
    QTRY_VERIFY(picker->property("opened").toBool());
    QObject *cancelPickerAgain = findDeep(win, "folderPickerCancelButton");
    QVERIFY(cancelPickerAgain);
    QVERIFY(click(cancelPickerAgain));
    QVERIFY(waitLoaderEmpty(win, "gameDirectoryPickerLoader"));
    QObject *cancelDialogAgain = findIn(win, dlg, "cancelGameDirectory");
    QVERIFY(cancelDialogAgain);
    QVERIFY(click(cancelDialogAgain));
    QTRY_VERIFY(loaderItem(win, "gameDirectoryLoader") == nullptr);
    QCOMPARE(win->property("confirmCount").toInt(), 0);
    QCOMPARE(win->property("confirmPath").toString(), QString());
    QCOMPARE(textOf(win, "managedGamePath"), fix("/plain"));
    QVERIFY(!findDeep(win, "folderPicker"));
}

void FolderPickerTests::importDialogPickerBackfill()
{
    QQmlApplicationEngine engine;
    watchEngine(engine);
    QObject *win = loadWindow(engine, importDialogWrapper());
    QVERIFY(win);
    QObject *dlg = loaderItem(win, "testImportDialogLoader");
    QVERIFY2(dlg, "ImportDialog.qml 应能加载");
    QCOMPARE(dlg->property("objectName").toString(), QString("importDialog"));
    QObject *loader = findIn(win, dlg, "importFolderPickerLoader");
    QVERIFY2(loader, "ImportDialog 应使用按需 Loader 承载 FolderPicker");
    QCOMPARE(loader->property("active").toBool(), false);
    QVERIFY(loader->property("item").value<QObject *>() == nullptr);
    QVERIFY2(!findDeep(win, "folderPicker"), "导入对话框打开前不应实例化选择器");

    QVERIFY(QMetaObject::invokeMethod(dlg, "open"));
    QTRY_VERIFY(dlg->property("opened").toBool());
    QTest::qWait(80);
    QCOMPARE(win->property("previewCount").toInt(), 0);
    QCOMPARE(loader->property("active").toBool(), false);

    QObject *browse = findDeep(win, "importBrowseButton");
    QVERIFY(browse);
    QVERIFY(click(browse));
    QObject *picker = nullptr;
    QTRY_VERIFY((picker = loader->property("item").value<QObject *>()) != nullptr);
    QTRY_VERIFY(picker->property("opened").toBool());
    QCOMPARE(win->property("previewCount").toInt(), 0);

    QObject *field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/sub 目录 #1%25"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/sub 目录 #1%25"));
    QCOMPARE(win->property("previewCount").toInt(), 0);
    QObject *confirm = findDeep(win, "folderPickerConfirmButton");
    QVERIFY(confirm);
    QVERIFY(click(confirm));
    QVERIFY(waitLoaderEmpty(win, "importFolderPickerLoader"));
    QTRY_COMPARE(win->property("observedSourcePath").toString(), fix("/sub 目录 #1%25"));
    QCOMPARE(win->property("previewCount").toInt(), 1);
    QCOMPARE(win->property("previewedSource").toString(), fix("/sub 目录 #1%25"));
    QTRY_COMPARE(textOf(win, "importSourceField"), fix("/sub 目录 #1%25"));
    QVERIFY(dlg->property("opened").toBool());
    QVERIFY(!findDeep(win, "folderPicker"));

    // 再次浏览后取消：来源与预览均不变
    QVERIFY(click(browse));
    QTRY_VERIFY((picker = loader->property("item").value<QObject *>()) != nullptr);
    QTRY_VERIFY(picker->property("opened").toBool());
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/sub 目录 #1%25"));
    field = findDeep(win, "folderPickerPathField");
    QVERIFY(field);
    field->setProperty("text", fix("/plain"));
    QVERIFY(QMetaObject::invokeMethod(picker, "navigateFromField"));
    QTRY_COMPARE(picker->property("currentFolder").toString(), fix("/plain"));
    QObject *cancel = findDeep(win, "folderPickerCancelButton");
    QVERIFY(cancel);
    QVERIFY(click(cancel));
    QVERIFY(waitLoaderEmpty(win, "importFolderPickerLoader"));
    QCOMPARE(win->property("observedSourcePath").toString(), fix("/sub 目录 #1%25"));
    QCOMPARE(win->property("previewCount").toInt(), 1);
    QCOMPARE(textOf(win, "importSourceField"), fix("/sub 目录 #1%25"));
}

void FolderPickerTests::pickerSourceConstraints()
{
    const QString picker = readResource(":/FolderPicker.qml");
    QVERIFY2(!picker.isEmpty(), "qml.qrc 应包含 FolderPicker.qml");
    QVERIFY(picker.contains("Qt.labs.folderlistmodel"));
    QVERIFY(picker.contains("FolderListModel"));
    QVERIFY(!picker.contains("QtQuick.Dialogs"));
    QVERIFY(!picker.contains("FolderDialog"));
    QVERIFY2(!QRegularExpression("#[0-9a-fA-F]{6}").match(picker).hasMatch(), "FolderPicker 不应写死十六进制颜色");
    QVERIFY(!picker.contains("Qt.rgba"));
    QVERIFY(!picker.contains("console.log"));
    QVERIFY(picker.contains("Kirigami.Theme."));
    QVERIFY(picker.contains("contrastRatio"));
    QVERIFY(picker.contains("directoryChosen"));

    const QStringList entries = {"GameDirectoryDialog.qml", "dialogs/ImportDialog.qml"};
    for (const QString &name : entries) {
        const QString source = readResource(":/" + name);
        QVERIFY2(!source.isEmpty(), qPrintable("qml.qrc 缺少 " + name));
        QVERIFY2(!source.contains("FolderDialog"), qPrintable(name + " 不应再使用原生 FolderDialog"));
        QVERIFY2(source.contains("FolderPicker.qml"), qPrintable(name + " 应加载 FolderPicker.qml"));
        QVERIFY2(source.contains("Loader"), qPrintable(name + " 应通过 Loader 按需加载"));
        QVERIFY2(source.contains("active: false"), qPrintable(name + " 的 Loader 应默认不激活"));
        QVERIFY2(source.contains("item.open()"), qPrintable(name + " 应在加载后打开选择器"));
        QVERIFY2(source.contains("active = false"), qPrintable(name + " 应在关闭后卸载选择器"));
        QVERIFY2(source.contains("directoryChosen.connect"), qPrintable(name + " 应只在确认选择后回填"));
    }

    // 首页不再直接承载选择器：真实入口是目录栏，经目录控制器请求后由 GameDirectoryDialog 按需加载。
    const QString home = readResource(":/pages/HomePage.qml");
    QVERIFY2(!home.isEmpty(), "qml.qrc 缺少 pages/HomePage.qml");
    QVERIFY2(home.contains("Shared.GameDirectoryBar"), "首页游戏目录入口应为 Shared.GameDirectoryBar");
    QVERIFY2(!home.contains("FolderPicker.qml"), "首页不应直接加载 FolderPicker.qml");
    QVERIFY2(!home.contains("FileDialog"), "首页不应再保留手动文件选择路径");
    const QString bar = readResource(":/GameDirectoryBar.qml");
    QVERIFY2(!bar.isEmpty(), "qml.qrc 缺少 GameDirectoryBar.qml");
    QVERIFY2(bar.contains("changeGameDirectory"), "首页目录栏应保留更改目录按钮");
    QVERIFY2(bar.contains("requestChange()"), "首页目录栏应经目录控制器请求更改");

    // 保留文件选择器：Java 在设置页，ZIP 在导入对话框，其它文件选择入口不动
    const QString settings = readResource(":/pages/SettingsPage.qml");
    QVERIFY(settings.contains("FileDialog {"));
    QVERIFY(settings.contains("javaFileDialog"));
    QVERIFY(readResource(":/dialogs/ImportDialog.qml").contains("FileDialog {"));
    QVERIFY(readResource(":/dialogs/ImportDialog.qml").contains("zipDialog"));
    QVERIFY(readResource(":/pages/ModsPage.qml").contains("FileDialog {"));
    QVERIFY(readResource(":/pages/DownloadPage.qml").contains("FileDialog {"));
}

int main(int argc, char **argv)
{
    // 隔离：离屏渲染 + 临时 HOME/XDG，不接触真实存档与凭据；必须在 QGuiApplication 之前设置。
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QTemporaryDir home;
    if (!home.isValid()) return 2;
    const QString config = home.path() + "/config";
    if (!QDir().mkpath(config)) return 2;
    qputenv("HOME", home.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", config.toUtf8());
    qputenv("XDG_DATA_HOME", (home.path() + "/data").toUtf8());
    qputenv("XDG_CACHE_HOME", (home.path() + "/cache").toUtf8());
    qputenv("XDG_STATE_HOME", (home.path() + "/state").toUtf8());
    const QString kdeGlobals = config + "/kdeglobals";
    const QString darkScheme = QStandardPaths::locate(QStandardPaths::GenericDataLocation, "color-schemes/BreezeDark.colors");
    if (!darkScheme.isEmpty()) QFile::copy(darkScheme, kdeGlobals);
    if (qEnvironmentVariableIsEmpty("QT_QUICK_CONTROLS_STYLE")) {
        const QString desktopStyle = QLibraryInfo::path(QLibraryInfo::QmlImportsPath) + "/org/kde/desktop";
        if (QDir(desktopStyle).exists()) qputenv("QT_QUICK_CONTROLS_STYLE", "org.kde.desktop");
    }

    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("laoqijun");
    QCoreApplication::setApplicationName("tst_folderpicker");
    kde_theme::applyDesktopIntegration(&app);

    FolderPickerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_folderpicker.moc"
