// 版本分区离线交互验证：不联网、不启动游戏、不读写真实游戏目录。
// 通过专属 harness（tests/versionpane_harness.qml，按 InstanceWindow 740×580 最小尺寸布局复刻）加载
// qml/dialogs/InstanceVersionPane.qml 与 VersionInstallPanel.qml；上下文注入 FakeComponentManager
// （实现约定契约：info/action/beginInstall/applyInstall/offerAlternatives/chooseAlternative/endInstall/cancel）
// 与 FakeInstaller（镜像 DownloadController 的版本清单/加载器/OptiFine 选择接口），驱动真实鼠标点击与 QML 调用。
#include <QtTest>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QGuiApplication>
#include <QMetaObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopedPointer>
#include <QSet>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

#include "catalog.h"
#include "i18n.h"
#include "versionlistmodel.h"

namespace {

QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    const auto children = root->childItems();
    for (QQuickItem *child : children) {
        if (QQuickItem *found = findItem(child, name))
            return found;
    }
    return nullptr;
}

QObject *findObject(QObject *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    const auto children = root->children();
    for (QObject *child : children) {
        if (QObject *found = findObject(child, name))
            return found;
    }
    return nullptr;
}

QPoint sceneCenter(QQuickItem *item)
{
    return item->mapToScene(item->boundingRect().center()).toPoint();
}

QRectF sceneRect(QQuickItem *item)
{
    return QRectF(item->mapToScene(QPointF(0, 0)), QSizeF(item->width(), item->height()));
}

[[maybe_unused]] QVariant call0(QObject *obj, const char *method)
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(obj, method, Q_RETURN_ARG(QVariant, ret));
    if (!ok) qWarning() << "invoke failed:" << method;
    return ret;
}
QVariant call1(QObject *obj, const char *method, const QVariant &a)
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(obj, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, a));
    if (!ok) qWarning() << "invoke failed:" << method << a;
    return ret;
}
QVariant call2(QObject *obj, const char *method, const QVariant &a, const QVariant &b)
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(obj, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, a), Q_ARG(QVariant, b));
    if (!ok) qWarning() << "invoke failed:" << method << a << b;
    return ret;
}
QVariant call3(QObject *obj, const char *method, const QVariant &a, const QVariant &b, const QVariant &c)
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(obj, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, a), Q_ARG(QVariant, b), Q_ARG(QVariant, c));
    if (!ok) qWarning() << "invoke failed:" << method << a << b << c;
    return ret;
}

// ---------------- FakeInstaller：镜像 DownloadController 的版本/加载器/OptiFine 接口 ----------------
class FakeInstaller : public QObject {
    Q_OBJECT
    Q_PROPERTY(VersionListModel *versionModel READ versionModel CONSTANT)
    Q_PROPERTY(QString selectedVersionId READ selectedVersionId NOTIFY selectionChanged)
    Q_PROPERTY(QVariantMap selectedVersion READ selectedVersion NOTIFY selectionChanged)
    Q_PROPERTY(bool catalogLoading READ catalogLoading NOTIFY catalogChanged)
    Q_PROPERTY(bool catalogLoaded READ catalogLoaded NOTIFY catalogChanged)
    Q_PROPERTY(QString catalogError READ catalogError NOTIFY catalogChanged)
    Q_PROPERTY(QVariantList loaderFamilies READ loaderFamilies NOTIFY loadersChanged)
    Q_PROPERTY(QString loaderFamily READ loaderFamily NOTIFY loaderSelectionChanged)
    Q_PROPERTY(QString loaderFamilyName READ loaderFamilyName NOTIFY loaderSelectionChanged)
    Q_PROPERTY(QString loaderBuild READ loaderBuild NOTIFY loaderSelectionChanged)
    Q_PROPERTY(bool loadersLoading READ loadersLoading NOTIFY loadersChanged)
    Q_PROPERTY(QString loaderStatus READ loaderStatus NOTIFY loadersChanged)
    Q_PROPERTY(QString loaderError READ loaderError NOTIFY previewChanged)
    Q_PROPERTY(bool optiFineLoading READ optiFineLoading NOTIFY optiFineChanged)
    Q_PROPERTY(QVariantList optiFineBuilds READ optiFineBuilds NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFineBuild READ optiFineBuild NOTIFY optiFineChanged)
    Q_PROPERTY(bool optiFineEnabled READ optiFineEnabled NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFineStatus READ optiFineStatus NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFineGuidance READ optiFineGuidance NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePackagePath READ optiFinePackagePath NOTIFY optiFineChanged)
    Q_PROPERTY(bool optiFinePackageReady READ optiFinePackageReady NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePackageMessage READ optiFinePackageMessage NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePackageProblem READ optiFinePackageProblem NOTIFY optiFineChanged)
    Q_PROPERTY(QString optiFinePageUrl READ optiFinePageUrl NOTIFY optiFineChanged)

public:
    explicit FakeInstaller(QObject *parent = nullptr) : QObject(parent)
    {
        QVector<CatalogVersion> versions;
        auto addVersion = [&versions](const QString &id, const QString &type, const QString &date) {
            CatalogVersion v;
            v.id = id; v.type = type; v.releaseTime = date; v.url = QUrl("https://example.invalid/" + id + ".json");
            versions << v;
        };
        addVersion(QStringLiteral("1.20.2"), QStringLiteral("release"), QStringLiteral("2023-09-21T00:00:00+00:00"));
        addVersion(QStringLiteral("1.20.1"), QStringLiteral("release"), QStringLiteral("2023-06-12T00:00:00+00:00"));
        addVersion(QStringLiteral("1.19.4"), QStringLiteral("release"), QStringLiteral("2023-03-14T00:00:00+00:00"));
        addVersion(QStringLiteral("1.12.2"), QStringLiteral("release"), QStringLiteral("2017-09-18T00:00:00+00:00"));
        addVersion(QStringLiteral("24w14a"), QStringLiteral("snapshot"), QStringLiteral("2024-04-03T00:00:00+00:00"));
        addVersion(QStringLiteral("rd-132211"), QStringLiteral("old_alpha"), QStringLiteral("2009-05-13T00:00:00+00:00"));
        m_model.setVersions(versions, QStringLiteral("1.20.2"), QStringLiteral("24w14a"));

        auto entry = [](const QString &build, const QString &label) {
            QVariantMap m; m.insert(QStringLiteral("build"), build); m.insert(QStringLiteral("label"), label); return m;
        };
        auto family = [](const QString &key, const QString &name, const QVariantList &entries, const QString &status) {
            QVariantMap m; m.insert(QStringLiteral("key"), key); m.insert(QStringLiteral("name"), name);
            m.insert(QStringLiteral("entries"), entries); m.insert(QStringLiteral("error"), QString());
            m.insert(QStringLiteral("status"), status); return m;
        };
        m_families << family(QStringLiteral("none"), QStringLiteral("原版"), QVariantList(), QStringLiteral("只安装原版游戏"));
        m_families << family(QStringLiteral("fabric"), QStringLiteral("Fabric Loader"),
                             QVariantList{entry(QStringLiteral("0.15.11"), QStringLiteral("Fabric Loader 0.15.11（推荐）")),
                                          entry(QStringLiteral("0.15.10"), QStringLiteral("Fabric Loader 0.15.10（测试版）"))},
                             QStringLiteral("Fabric Loader：2 个可用构建"));
        m_families << family(QStringLiteral("forge"), QStringLiteral("Forge"),
                             QVariantList{entry(QStringLiteral("47.2.0"), QStringLiteral("Forge 47.2.0（推荐）"))},
                             QStringLiteral("Forge：1 个可用构建"));

        QVariantMap b1; b1.insert(QStringLiteral("build"), QStringLiteral("HD_U_I6"));
        b1.insert(QStringLiteral("label"), QStringLiteral("OptiFine HD U I6（推荐）"));
        QVariantMap b2; b2.insert(QStringLiteral("build"), QStringLiteral("HD_U_I5"));
        b2.insert(QStringLiteral("label"), QStringLiteral("OptiFine HD U I5"));
        m_optiFineBuilds << b1 << b2;
    }

    VersionListModel *versionModel() { return &m_model; }
    QString selectedVersionId() const { return m_selectedVersionId; }
    QVariantMap selectedVersion() const { QVariantMap m; m.insert(QStringLiteral("id"), m_selectedVersionId); return m; }
    bool catalogLoading() const { return false; }
    bool catalogLoaded() const { return true; }
    QString catalogError() const { return QString(); }
    QVariantList loaderFamilies() const { return m_families; }
    QString loaderFamily() const { return m_loaderFamily; }
    QString loaderFamilyName() const { return m_loaderFamilyName; }
    QString loaderBuild() const { return m_loaderBuild; }
    bool loadersLoading() const { return false; }
    QString loaderStatus() const { return m_loaderStatus; }
    QString loaderError() const { return QString(); }
    bool optiFineLoading() const { return false; }
    QVariantList optiFineBuilds() const { return m_optiFineBuilds; }
    QString optiFineBuild() const { return m_optiFineBuild; }
    bool optiFineEnabled() const { return m_optiFineEnabled; }
    QString optiFineStatus() const { return m_optiFineStatus; }
    QString optiFineGuidance() const { return m_optiFineGuidance; }
    QString optiFinePackagePath() const { return m_packagePath; }
    bool optiFinePackageReady() const { return m_packageReady; }
    QString optiFinePackageMessage() const { return m_packageMessage; }
    QString optiFinePackageProblem() const { return m_packageProblem; }
    QString optiFinePageUrl() const { return QStringLiteral("https://optifine.net/downloads"); }

    Q_INVOKABLE bool selectVersion(const QString &id)
    {
        if (id.trimmed().isEmpty()) return false;
        if (m_selectedVersionId != id) { m_selectedVersionId = id; emit selectionChanged(); }
        return true;
    }
    Q_INVOKABLE bool selectLoaderFamily(const QString &key)
    {
        bool known = false;
        for (const QVariant &v : m_families) {
            if (v.toMap().value(QStringLiteral("key")).toString() == key) { known = true; break; }
        }
        if (!known) return false;
        m_loaderFamily = key;
        m_loaderFamilyName = QStringLiteral("原版");
        m_loaderBuild.clear();
        m_loaderStatus = QStringLiteral("已选择 ") + key;
        for (const QVariant &v : m_families) {
            const QVariantMap m = v.toMap();
            if (m.value(QStringLiteral("key")).toString() != key) continue;
            m_loaderFamilyName = m.value(QStringLiteral("name")).toString();
            m_loaderStatus = m.value(QStringLiteral("status")).toString();
            const QVariantList entries = m.value(QStringLiteral("entries")).toList();
            if (!entries.isEmpty())
                m_loaderBuild = entries.first().toMap().value(QStringLiteral("build")).toString();
            break;
        }
        emit loadersChanged();
        emit loaderSelectionChanged();
        return true;
    }
    Q_INVOKABLE bool selectLoaderBuild(const QString &build)
    {
        if (m_loaderBuild == build) return true;
        m_loaderBuild = build;
        emit loaderSelectionChanged();
        return true;
    }
    Q_INVOKABLE bool selectOptiFine(const QString &build)
    {
        m_optiFineBuild = build;
        m_optiFineEnabled = !build.isEmpty();
        if (m_optiFineEnabled) {
            m_optiFineStatus = QStringLiteral("已启用 ") + build + QStringLiteral("：需要对应版本的本地安装包");
            m_optiFineGuidance = QStringLiteral("请从 OptiFine 官网下载 ") + build + QStringLiteral(" 的安装包，再选择本地安装包。");
            if (m_packagePath.isEmpty())
                m_packageProblem = QStringLiteral("尚未选择本地安装包。");
        } else {
            m_optiFineBuild.clear();
            m_optiFineStatus = QStringLiteral("不安装 OptiFine");
            m_optiFineGuidance.clear();
            m_packagePath.clear(); m_packageReady = false; m_packageMessage.clear(); m_packageProblem.clear();
        }
        emit optiFineChanged();
        return true;
    }
    Q_INVOKABLE bool selectOptiFinePackage(const QString &path)
    {
        ++m_packageSelectCount;
        const QString p = path.trimmed();
        if (p.toLower().endsWith(QStringLiteral(".jar"))) {
            m_packagePath = p; m_packageReady = true;
            m_packageMessage = QStringLiteral("已选择本地安装包：") + QFileInfo(p).fileName();
            m_packageProblem.clear();
        } else {
            m_packagePath = p; m_packageReady = false; m_packageMessage.clear();
            m_packageProblem = QStringLiteral("所选文件不是 .jar 安装包，请重新选择。");
        }
        emit optiFineChanged();
        return m_packageReady;
    }
    Q_INVOKABLE void clearOptiFinePackage()
    {
        m_packagePath.clear(); m_packageReady = false; m_packageMessage.clear(); m_packageProblem.clear();
        emit optiFineChanged();
    }
    Q_INVOKABLE void loadCatalog() { ++m_catalogLoadCount; emit catalogChanged(); }
    Q_INVOKABLE void refresh() { ++m_catalogLoadCount; emit catalogChanged(); }
    Q_INVOKABLE void cancel() { ++m_cancelCount; emit optiFineChanged(); }

    int catalogLoadCount() const { return m_catalogLoadCount; }
    int packageSelectCount() const { return m_packageSelectCount; }

signals:
    void selectionChanged();
    void catalogChanged();
    void loadersChanged();
    void loaderSelectionChanged();
    void optiFineChanged();
    void previewChanged();

private:
    VersionListModel m_model;
    QString m_selectedVersionId;
    QVariantList m_families;
    QString m_loaderFamily = QStringLiteral("none");
    QString m_loaderFamilyName = QStringLiteral("原版");
    QString m_loaderBuild;
    QString m_loaderStatus = QStringLiteral("只安装原版游戏");
    QVariantList m_optiFineBuilds;
    QString m_optiFineBuild;
    bool m_optiFineEnabled = false;
    QString m_optiFineStatus = QStringLiteral("不安装 OptiFine");
    QString m_optiFineGuidance;
    QString m_packagePath;
    bool m_packageReady = false;
    QString m_packageMessage;
    QString m_packageProblem;
    int m_catalogLoadCount = 0;
    int m_packageSelectCount = 0;
    int m_cancelCount = 0;
};

// ---------------- FakeManager：实现 ComponentManager 约定契约 ----------------
class FakeManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString activeId READ activeId NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QVariantList alternatives READ alternatives NOTIFY statusChanged)
    Q_PROPERTY(QString errorOwnerId READ errorOwnerId NOTIFY statusChanged)
    Q_PROPERTY(QString statusOwnerId READ statusOwnerId NOTIFY statusChanged)
    Q_PROPERTY(QString alternativesOwnerId READ alternativesOwnerId NOTIFY statusChanged)
    Q_PROPERTY(QString conflictOwnerId READ conflictOwnerId NOTIFY statusChanged)
    Q_PROPERTY(QString conflictReason READ conflictReason NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap errorMessage READ errorMessage NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap conflictReasonMessage READ conflictReasonMessage NOTIFY statusChanged)

public:
    struct Call { QString op; QString key; QString value; };
    struct Snapshot { QVariantMap state; QSet<QString> disabled; };

    explicit FakeManager(QObject *parent = nullptr) : QObject(parent) { reset(); }

    void setInstaller(FakeInstaller *installer) { m_installer = installer; }
    bool busy() const { return m_busy; }
    QString activeId() const { return m_activeId; }
    QString error() const { return m_error; }
    QString status() const { return m_status; }
    QVariantList alternatives() const { return m_alternatives; }
    QString errorOwnerId() const { return m_errorOwner; }
    QString statusOwnerId() const { return m_statusOwner; }
    QString alternativesOwnerId() const { return m_alternativesOwner; }
    QString conflictOwnerId() const { return m_conflictOwner; }
    QString conflictReason() const { return m_conflictReason; }
    QVariantMap errorMessage() const { return snapshotText(m_errorToken, m_error); }
    QVariantMap statusMessage() const { return snapshotText(m_statusToken, m_status); }
    QVariantMap conflictReasonMessage() const { return snapshotText(m_conflictToken, m_conflictReason); }
    // 与 ComponentManager 一致：快照只保存稳定键与原始参数，messageText(token) 按当前语言渲染。
    Q_INVOKABLE QString messageText(qint64 token) const
    {
        const auto it = m_retained.constFind(token);
        if (it == m_retained.constEnd()) return QString();
        return it->keyed ? i18n::message(it->key, it->args).render() : it->raw;
    }
    // 测试稳定消息模式：仅本用例打开，既有两个中文断言用例保持原样。
    void setStableMessages(bool value) { m_stableMessages = value; }

    void setLoader(const QString &family, const QString &version)
    {
        m_state.insert(QStringLiteral("loaderFamily"), family);
        m_state.insert(QStringLiteral("loaderVersion"), family == QStringLiteral("none") ? QString() : version);
    }
    void setOptiFine(const QString &build) { m_state.insert(QStringLiteral("optiFine"), build); }
    void setPatches(const QStringList &patches) { m_state.insert(QStringLiteral("patches"), patches); }
    void setReplacement(const QString &url) { m_state.insert(QStringLiteral("replacement"), url); }
    void setNoAlternatives(bool value) { m_noAlternatives = value; }
    // 行操作冲突（如启用与 OptiFine 不兼容的加载器）：控制器返回 false + error + 备选/无备选状态。
    void setActionConflict(bool enabled, bool withAlternatives = true) { m_actionConflict = enabled; m_actionConflictWithAlternatives = withAlternatives; }
    void setAsyncApply(bool value) { m_asyncApply = value; }
    void setHasRollback(bool value) { m_hasUndo = value; }
    // busy=true 模拟另一个实例的会话正在执行任务（全局 busy 为真但 activeId 不属于本实例）。
    void setForeignSession(const QString &otherId, bool busy = false)
    {
        m_activeId = otherId;
        m_error = QStringLiteral("另一个实例的错误信息");
        m_errorOwner = otherId;
        m_statusOwner = otherId;
        m_busy = busy;
        emit busyChanged();
        emit statusChanged();
    }
    void clearForeignSession()
    {
        m_activeId.clear(); m_error.clear(); m_errorOwner.clear(); m_statusOwner.clear(); m_busy = false;
        emit busyChanged(); emit statusChanged();
    }
    QString stateValue(const QString &key) const { return m_state.value(key).toString(); }
    QStringList patches() const { return m_state.value(QStringLiteral("patches")).toStringList(); }
    QList<Call> actions() const { return m_actions; }
    Call lastAction() const { return m_actions.isEmpty() ? Call{} : m_actions.last(); }
    int beginCount() const { return m_beginCount; }
    int applyCount() const { return m_applyCount; }
    int endInstallCount() const { return m_endInstallCount; }
    // 包含被拒绝的调用尝试（例如对不属于自己的 activeId 调用 endInstall），用于验证不误释放他人会话。
    int endInstallAttempts() const { return m_endInstallAttempts; }
    int offerCount() const { return m_offerCount; }
    int chooseCount() const { return m_chooseCount; }
    int cancelCount() const { return m_cancelCount; }
    int reloadCount() const { return m_reloadCount; }
    int openGameCount() const { return m_openGameCount; }
    int openLibrariesCount() const { return m_openLibrariesCount; }
    int repairCount() const { return m_repairCount; }

    Q_INVOKABLE QVariantMap info(const QString &id)
    {
        QVariantMap map;
        if (id != QStringLiteral("inst-a")) return map;
        const QString family = m_state.value(QStringLiteral("loaderFamily")).toString();
        const QString optiFine = m_state.value(QStringLiteral("optiFine")).toString();
        const QString replacement = m_state.value(QStringLiteral("replacement")).toString();
        map.insert(QStringLiteral("id"), id);
        map.insert(QStringLiteral("name"), m_state.value(QStringLiteral("name")));
        map.insert(QStringLiteral("minecraft"), m_state.value(QStringLiteral("minecraft")));
        map.insert(QStringLiteral("loader"), family == QStringLiteral("none") ? QString() : family);
        map.insert(QStringLiteral("loaderVersion"), m_state.value(QStringLiteral("loaderVersion")));
        map.insert(QStringLiteral("optiFine"), optiFine);
        map.insert(QStringLiteral("lwjgl"), m_state.value(QStringLiteral("lwjgl")));
        map.insert(QStringLiteral("hasRollback"), m_hasUndo);
        map.insert(QStringLiteral("versionDirectory"), m_state.value(QStringLiteral("versionDirectory")));
        map.insert(QStringLiteral("instanceDirectory"), m_state.value(QStringLiteral("instanceDirectory")));
        map.insert(QStringLiteral("librariesDirectory"), m_state.value(QStringLiteral("librariesDirectory")));
        map.insert(QStringLiteral("lwjglChoices"), QStringList{QStringLiteral("3.4.3"), QStringLiteral("3.3.3"), QStringLiteral("3.2.2")});
        QVariantList local;
        { QVariantMap m; m.insert(QStringLiteral("title"), QStringLiteral("1.19.4（本地）")); m.insert(QStringLiteral("path"), QStringLiteral("/tmp/game/versions/1.19.4")); local << m; }
        { QVariantMap m; m.insert(QStringLiteral("title"), QStringLiteral("1.20.1（本地）")); m.insert(QStringLiteral("path"), QStringLiteral("/tmp/game/versions/1.20.1")); local << m; }
        map.insert(QStringLiteral("localVersions"), local);

        // 行结构与真实 ComponentManager::info(id) 对齐：loader/optifine/replacement 行始终存在，
        // 未安装/未设置时 enabled=false、canToggle/canRemove=false；版本列是展示文本。
        QVariantList rows;
        const bool loaderPresent = family != QStringLiteral("none");
        const bool loaderDisabled = loaderPresent && m_disabled.contains(QStringLiteral("loader"));
        const bool optiFinePresent = !optiFine.isEmpty();
        const bool optiFineDisabled = optiFinePresent && m_disabled.contains(QStringLiteral("optifine"));
        const bool replacementPresent = !replacement.isEmpty();
        const bool replacementDisabled = replacementPresent && m_disabled.contains(QStringLiteral("replacement"));
        auto addRow = [&rows](const QString &key, const QString &name, const QString &version,
                              bool enabled, bool canToggle, bool canMoveUp, bool canMoveDown, bool canRemove,
                              bool canChange, const QString &detail) {
            QVariantMap r;
            r.insert(QStringLiteral("key"), key);
            r.insert(QStringLiteral("name"), name);
            r.insert(QStringLiteral("version"), version);
            r.insert(QStringLiteral("enabled"), enabled);
            r.insert(QStringLiteral("canToggle"), canToggle);
            r.insert(QStringLiteral("canMoveUp"), canMoveUp);
            r.insert(QStringLiteral("canMoveDown"), canMoveDown);
            r.insert(QStringLiteral("canRemove"), canRemove);
            r.insert(QStringLiteral("canChange"), canChange);
            r.insert(QStringLiteral("detail"), detail);
            rows << r;
        };
        addRow(QStringLiteral("minecraft"), QStringLiteral("Minecraft"),
               m_state.value(QStringLiteral("minecraft")).toString(), true, false, false, false, false, true,
               QStringLiteral("基础游戏版本，不能禁用或删除；可在安装面板更换版本。"));
        addRow(QStringLiteral("lwjgl"), QStringLiteral("LWJGL"),
               m_state.value(QStringLiteral("lwjgl")).toString(), true, false, false, false, false, true,
               QStringLiteral("已指定 LWJGL %1；必要运行库，不能禁用或删除。").arg(m_state.value(QStringLiteral("lwjgl")).toString()));
        QString loaderShown = QStringLiteral("未安装");
        if (loaderPresent) {
            loaderShown = (family == QStringLiteral("forge") ? QStringLiteral("Forge ") : QStringLiteral("Fabric Loader "))
                          + m_state.value(QStringLiteral("loaderVersion")).toString()
                          + (loaderDisabled ? QStringLiteral("（已禁用）") : QString());
        }
        addRow(QStringLiteral("loader"), QStringLiteral("模组加载器"), loaderShown,
               loaderPresent && !loaderDisabled, loaderPresent, false, false, loaderPresent, true,
               !loaderPresent ? QStringLiteral("未启用；可在安装面板选择加载器并安装。")
                              : (loaderDisabled ? QStringLiteral("已禁用并保留；启用后恢复加载器；也可移除。")
                                                : QStringLiteral("已启用；可禁用（保留以便恢复）或移除；切换加载器或版本请使用安装面板。")));
        QString optiFineShown = QStringLiteral("未安装");
        if (optiFinePresent)
            optiFineShown = optiFine + (optiFineDisabled ? QStringLiteral("（已禁用）") : QString());
        addRow(QStringLiteral("optifine"), QStringLiteral("OptiFine"), optiFineShown,
               optiFinePresent && !optiFineDisabled, optiFinePresent, false, false, optiFinePresent, true,
               !optiFinePresent ? QStringLiteral("未启用；可在安装面板选择 OptiFine 并安装（需要匹配的官方本地安装包或已缓存的官方安装包）。")
                                : (optiFineDisabled ? QStringLiteral("已禁用并保留；启用后恢复 OptiFine %1（组合模式需要受管的组合模组）。").arg(optiFine)
                                                    : QStringLiteral("已启用（独立版本目录，不添加额外模组）；可禁用（保留以便恢复）或移除。")));
        QString replacementShown = QStringLiteral("未设置");
        if (replacementPresent)
            replacementShown = QStringLiteral("SHA256 ") + QFileInfo(replacement).fileName() + (replacementDisabled ? QStringLiteral("（已禁用）") : QString());
        addRow(QStringLiteral("replacement"), QStringLiteral("替换客户端 JAR"), replacementShown,
               replacementPresent && !replacementDisabled, replacementPresent, false, false, replacementPresent, true,
               !replacementPresent ? QStringLiteral("未设置；可选择本地 JAR 替换客户端。")
                                   : QStringLiteral("以本地 JAR 整体替换客户端（SHA256 校验）；可禁用、移除或更换。"));
        const QStringList patchList = m_state.value(QStringLiteral("patches")).toStringList();
        for (int i = 0; i < patchList.size(); ++i) {
            const QString patchKey = QStringLiteral("patch:%1").arg(i);
            const bool patchDisabled = m_disabled.contains(patchKey);
            addRow(patchKey, QStringLiteral("补丁 %1").arg(i + 1), QStringLiteral("SHA256 ") + QFileInfo(patchList.at(i)).fileName(),
                   !patchDisabled, true, i > 0, i < patchList.size() - 1, true, false,
                   QStringLiteral("补丁 %1：覆盖客户端 JAR 中的同名条目；后列出的补丁优先。").arg(i + 1));
        }
        map.insert(QStringLiteral("rows"), rows);
        return map;
    }

    Q_INVOKABLE bool action(const QString &id, const QString &op, const QString &key, const QString &value)
    {
        m_actor = id;
        m_actions.append(Call{op, key, value});
        if (id != QStringLiteral("inst-a")) return fail(QStringLiteral("实例不存在或已被删除。"));
        if (m_busy) return fail(QStringLiteral("正在处理上一个操作，请稍候…"));
        if (m_activeId.size() > 0 && m_activeId != id)
            return fail(QStringLiteral("另一个实例正在进行安装会话，请先关闭它。"));
        if (m_actionConflict && op == QStringLiteral("toggle") && key == QStringLiteral("loader")) {
            m_conflict = false;
            m_error = QStringLiteral("启用 Forge 与 OptiFine HD U I6 的组合没有发布方兼容依据。");
            m_errorOwner = id;
            m_statusOwner = id;
            m_conflictOwner = id;
            m_conflictReason = m_error;
            if (m_actionConflictWithAlternatives) {
                m_alternatives = actionConflictAlternatives();
                m_alternativesOwner = id;
                m_status = QStringLiteral("存在冲突：") + m_error + QStringLiteral(" 可选择兼容候选（换成兼容版本），或保留当前组件。");
            } else {
                m_alternatives.clear();
                m_alternativesOwner.clear();
                m_status = m_error + QStringLiteral(" 没有可证明兼容的备选，保留现状。");
            }
            emit statusChanged();
            return false;
        }
        if (op == QStringLiteral("toggle")) {
            if (key == QStringLiteral("minecraft") || key == QStringLiteral("lwjgl"))
                return fail(QStringLiteral("基础组件不可停用。"));
            if (!rowExists(key)) return fail(QStringLiteral("未找到所选组件。"));
            m_undo = snapshot(); m_hasUndo = true;
            if (m_disabled.contains(key)) m_disabled.remove(key); else m_disabled.insert(key);
            return done(QStringLiteral("已更新组件启用状态。"));
        }
        if (op == QStringLiteral("remove")) {
            if (key == QStringLiteral("minecraft") || key == QStringLiteral("lwjgl")) {
                if (m_stableMessages) return failKey(QStringLiteral("components.error.minecraft_required"));
                return fail(QStringLiteral("基础组件（Minecraft 与必要 LWJGL）不可删除。"));
            }
            const QString family = m_state.value(QStringLiteral("loaderFamily")).toString();
            if (key == QStringLiteral("loader") && family != QStringLiteral("none")) {
                m_undo = snapshot(); m_hasUndo = true;
                m_state.insert(QStringLiteral("loaderFamily"), QStringLiteral("none"));
                m_state.insert(QStringLiteral("loaderVersion"), QString());
                m_disabled.remove(QStringLiteral("loader"));
                return done(QStringLiteral("已删除模组加载器。"));
            }
            if (key == QStringLiteral("optifine") && !m_state.value(QStringLiteral("optiFine")).toString().isEmpty()) {
                m_undo = snapshot(); m_hasUndo = true;
                m_state.insert(QStringLiteral("optiFine"), QString());
                m_disabled.remove(QStringLiteral("optifine"));
                return done(QStringLiteral("已删除 OptiFine。"));
            }
            if (key == QStringLiteral("replacement") && !m_state.value(QStringLiteral("replacement")).toString().isEmpty()) {
                m_undo = snapshot(); m_hasUndo = true;
                m_state.insert(QStringLiteral("replacement"), QString());
                m_disabled.remove(QStringLiteral("replacement"));
                return done(QStringLiteral("已移除 Minecraft.jar 替换。"));
            }
            if (key.startsWith(QStringLiteral("patch:"))) {
                const int index = key.mid(6).toInt();
                QStringList patchList = m_state.value(QStringLiteral("patches")).toStringList();
                if (index < 0 || index >= patchList.size()) return fail(QStringLiteral("未找到所选补丁。"));
                m_undo = snapshot(); m_hasUndo = true;
                patchList.removeAt(index);
                m_state.insert(QStringLiteral("patches"), patchList);
                m_disabled.clear();
                return done(QStringLiteral("已删除补丁。"));
            }
            return fail(QStringLiteral("未找到所选组件。"));
        }
        if (op == QStringLiteral("up") || op == QStringLiteral("down")) {
            if (!key.startsWith(QStringLiteral("patch:")))
                return fail(QStringLiteral("只有补丁支持调整顺序。"));
            const int index = key.mid(6).toInt();
            QStringList patchList = m_state.value(QStringLiteral("patches")).toStringList();
            const int target = op == QStringLiteral("up") ? index - 1 : index + 1;
            if (index < 0 || index >= patchList.size() || target < 0 || target >= patchList.size())
                return fail(QStringLiteral("该组件已无法继续移动。"));
            m_undo = snapshot(); m_hasUndo = true;
            patchList.swapItemsAt(index, target);
            m_state.insert(QStringLiteral("patches"), patchList);
            return done(QStringLiteral("已调整补丁顺序；越靠后越优先。"));
        }
        if (op == QStringLiteral("rollback")) {
            if (!m_hasUndo) return fail(QStringLiteral("没有可回滚的上次成功变更。"));
            m_state = m_undo.state; m_disabled = m_undo.disabled; m_hasUndo = false;
            return done(QStringLiteral("已回滚到上次成功变更前的状态。"));
        }
        if (op == QStringLiteral("reload")) {
            ++m_reloadCount;
            m_error.clear(); m_status = QStringLiteral("已重新读取版本组件。");
            emit statusChanged(); emit changed(id);
            return true;
        }
        if (op == QStringLiteral("openGame")) { ++m_openGameCount; m_error.clear(); emit statusChanged(); return true; }
        if (op == QStringLiteral("openLibraries")) { ++m_openLibrariesCount; m_error.clear(); emit statusChanged(); return true; }
        if (op == QStringLiteral("repair")) {
            ++m_repairCount;
            m_error.clear(); m_status = QStringLiteral("全部下载完成（离线模拟）。");
            emit statusChanged(); return true;
        }
        if (op == QStringLiteral("patch")) {
            if (!value.startsWith(QStringLiteral("file://"))) return fail(QStringLiteral("补丁需要本地 file URL。"));
            QStringList patchList = m_state.value(QStringLiteral("patches")).toStringList();
            m_undo = snapshot(); m_hasUndo = true;
            patchList << value;
            m_state.insert(QStringLiteral("patches"), patchList);
            return done(QStringLiteral("已把补丁加入本实例的 Minecraft.jar 列表。"));
        }
        if (op == QStringLiteral("replace")) {
            if (!value.startsWith(QStringLiteral("file://"))) return fail(QStringLiteral("替换文件需要本地 file URL。"));
            m_undo = snapshot(); m_hasUndo = true;
            m_state.insert(QStringLiteral("replacement"), value);
            return done(QStringLiteral("已设置本实例的 Minecraft.jar 替换文件。"));
        }
        if (op == QStringLiteral("lwjgl")) {
            m_undo = snapshot(); m_hasUndo = true;
            m_state.insert(QStringLiteral("lwjgl"), value.isEmpty() ? QStringLiteral("3.3.3") : value);
            return done(QStringLiteral("已切换本实例的 LWJGL 版本。"));
        }
        if (op == QStringLiteral("localVersion")) {
            if (!value.startsWith(QStringLiteral("/tmp/game/versions/"))) return fail(QStringLiteral("本地版本目录无效。"));
            const QString version = QFileInfo(value).fileName();
            m_undo = snapshot(); m_hasUndo = true;
            m_state.insert(QStringLiteral("minecraft"), version);
            m_state.insert(QStringLiteral("versionDirectory"), value);
            return done(QStringLiteral("已切换到本地版本 ") + version + QStringLiteral("。"));
        }
        return fail(QStringLiteral("未知操作：") + op);
    }

    Q_INVOKABLE bool beginInstall(const QString &id)
    {
        m_actor = id;
        ++m_beginCount;
        if (id != QStringLiteral("inst-a") && id != QStringLiteral("inst-b")) return fail(QStringLiteral("实例不存在或已被删除。"));
        if (m_busy) return fail(QStringLiteral("正在处理上一个操作，请稍候…"));
        if (!m_activeId.isEmpty() && m_activeId != id)
            return fail(QStringLiteral("另一个实例正在进行安装会话，请先关闭它。"));
        m_activeId = id;
        // 与真实控制器一致：只清理本实例自己的冲突/候选/消息，不抹掉另一个实例的候选。
        if (m_errorOwner.isEmpty() || m_errorOwner == id) { m_error.clear(); m_errorOwner.clear(); }
        if (m_statusOwner.isEmpty() || m_statusOwner == id) { m_status.clear(); m_statusOwner.clear(); }
        if (m_alternativesOwner.isEmpty() || m_alternativesOwner == id) { m_alternatives.clear(); m_alternativesOwner.clear(); }
        if (m_conflictOwner.isEmpty() || m_conflictOwner == id) { m_conflict = false; m_conflictOwner.clear(); m_conflictReason.clear(); }
        if (m_installer) {
            m_installer->selectVersion(m_state.value(QStringLiteral("minecraft")).toString());
            const QString family = m_state.value(QStringLiteral("loaderFamily")).toString();
            m_installer->selectLoaderFamily(family.isEmpty() ? QStringLiteral("none") : family);
            m_installer->selectLoaderBuild(m_state.value(QStringLiteral("loaderVersion")).toString());
            m_installer->selectOptiFine(m_state.value(QStringLiteral("optiFine")).toString());
        }
        emit busyChanged();
        emit statusChanged();
        return true;
    }

    Q_INVOKABLE bool applyInstall(const QString &id)
    {
        m_actor = id;
        ++m_applyCount;
        if (id != QStringLiteral("inst-a")) return fail(QStringLiteral("实例不存在或已被删除。"));
        if (m_activeId != id) return fail(QStringLiteral("安装会话不属于该实例，请重新打开面板。"));
        if (m_busy) return fail(QStringLiteral("正在应用更改，请稍候…"));
        if (!m_installer) return fail(QStringLiteral("版本安装器不可用。"));
        if (m_asyncApply) {
            m_busy = true; m_asyncPending = true;
            m_error.clear(); m_status = QStringLiteral("正在应用更改…");
            emit busyChanged(); emit statusChanged();
            return true;
        }
        return applyNow();
    }

    Q_INVOKABLE bool offerAlternatives(const QString &id)
    {
        m_actor = id;
        ++m_offerCount;
        if (m_activeId.size() > 0 && m_activeId != id) return fail(QStringLiteral("安装会话不属于该实例。"));
        if (m_actionConflict) {
            m_error = QStringLiteral("启用 Forge 与 OptiFine HD U I6 的组合没有发布方兼容依据。");
            m_errorOwner = id;
            m_statusOwner = id;
            m_conflictOwner = id;
            m_conflictReason = m_error;
            if (m_actionConflictWithAlternatives) {
                m_alternatives = actionConflictAlternatives();
                m_alternativesOwner = id;
                m_status = QStringLiteral("存在冲突：") + m_error + QStringLiteral(" 可选择兼容候选（换成兼容版本），或保留当前组件。");
                emit statusChanged();
                return true;
            }
            m_alternatives.clear();
            m_alternativesOwner.clear();
            m_status = m_error + QStringLiteral(" 没有可证明兼容的备选，保留现状。");
            emit statusChanged();
            return false;
        }
        if (!m_conflict || m_noAlternatives) {
            // 不拿另一个实例的候选为本次查询背书或清零；本实例的失败原因由调用方/面板保留。
            if (m_alternativesOwner.isEmpty() || m_alternativesOwner == id) { m_alternatives.clear(); m_alternativesOwner.clear(); }
            emit statusChanged();
            return false;
        }
        QVariantList list;
        { QVariantMap m;
          m.insert(QStringLiteral("title"), QStringLiteral("换成 Fabric Loader 0.15.11"));
          m.insert(QStringLiteral("description"), QStringLiteral("保留 OptiFine HD U I6 与 1.20.1；Fabric Loader 0.15.11 与 OptiFine 的组合已核对兼容。"));
          list << m; }
        { QVariantMap m;
          m.insert(QStringLiteral("title"), QStringLiteral("换成 OptiFine HD U I5"));
          m.insert(QStringLiteral("description"), QStringLiteral("保留 Forge 47.2.0；OptiFine HD U I5 与 Forge 47.2.0 的组合已核对兼容。"));
          list << m; }
        m_alternatives = list;
        emit statusChanged();
        return true;
    }

    Q_INVOKABLE bool chooseAlternative(const QString &id, int index)
    {
        m_actor = id;
        ++m_chooseCount;
        if (m_activeId.size() > 0 && m_activeId != id) return fail(QStringLiteral("安装会话不属于该实例。"));
        // 候选属于发起冲突的实例：另一个实例不能套用别人的候选（即使当前没有活动安装面板）。
        if (!m_alternativesOwner.isEmpty() && m_alternativesOwner != id)
            return fail(QStringLiteral("当前没有属于该实例的兼容候选；请先在本实例触发冲突并重新查看“换成兼容版本”。"));
        if (m_actionConflict) {
            if (!m_actionConflictWithAlternatives || index < 0 || index > 1)
                return fail(QStringLiteral("该备选版本当前不可用，已保留当前配置。"));
            // 真实控制器：选择备选会为该实例打开安装会话并调整 versionInstaller 选择（不写实例）。
            if (!beginInstall(id)) return false;
            if (!m_installer) return fail(QStringLiteral("版本安装器不可用。"));
            if (index == 0) {
                m_installer->selectLoaderFamily(QStringLiteral("forge"));
                m_installer->selectOptiFine(QString());
            } else {
                m_installer->selectLoaderFamily(QStringLiteral("fabric"));
                m_installer->selectOptiFine(QStringLiteral("HD_U_I6"));
            }
            m_actionConflict = false;
            m_error.clear(); m_errorOwner.clear(); m_alternatives.clear(); m_alternativesOwner.clear();
            m_conflictOwner.clear(); m_conflictReason.clear();
            m_status = QStringLiteral("已改为兼容候选：请点击「安装并应用」应用（仍需显式确认安装）。");
            m_statusOwner = id;
            emit statusChanged();
            return true;
        }
        if (!m_conflict || m_noAlternatives || index < 0 || index > 1)
            return fail(QStringLiteral("该备选版本当前不可用，已保留当前配置。"));
        if (!m_installer) return fail(QStringLiteral("版本安装器不可用。"));
        if (index == 0) m_installer->selectLoaderFamily(QStringLiteral("fabric"));
        else m_installer->selectOptiFine(QStringLiteral("HD_U_I5"));
        m_error.clear(); m_errorOwner.clear(); m_conflict = false; m_alternatives.clear(); m_alternativesOwner.clear();
        m_conflictOwner.clear(); m_conflictReason.clear();
        emit statusChanged();
        return true;
    }

    Q_INVOKABLE void endInstall(const QString &id)
    {
        m_actor = id;
        ++m_endInstallAttempts;
        if (m_activeId.size() > 0 && m_activeId != id) return;
        ++m_endInstallCount;
        m_activeId.clear(); m_busy = false; m_asyncPending = false;
        if (m_errorOwner.isEmpty() || m_errorOwner == id) { m_error.clear(); m_errorOwner.clear(); m_errorToken = 0; }
        if (m_statusOwner.isEmpty() || m_statusOwner == id) { m_status.clear(); m_statusOwner.clear(); m_statusToken = 0; }
        if (m_alternativesOwner.isEmpty() || m_alternativesOwner == id) { m_alternatives.clear(); m_alternativesOwner.clear(); }
        if (m_conflictOwner.isEmpty() || m_conflictOwner == id) { m_conflict = false; m_conflictOwner.clear(); m_conflictReason.clear(); }
        m_actionConflict = false;
        emit busyChanged();
        emit statusChanged();
    }

    Q_INVOKABLE void cancel()
    {
        ++m_cancelCount;
        if (m_asyncPending) {
            m_asyncPending = false; m_busy = false;
            m_status = QStringLiteral("已取消当前操作。");
            emit busyChanged(); emit statusChanged(); emit cancelled();
            return;
        }
        m_status = QStringLiteral("没有进行中的操作。");
        emit statusChanged();
    }

    void completeAsyncApply()
    {
        if (!m_asyncPending) return;
        m_asyncPending = false; m_busy = false;
        if (!m_installer) return;
        m_undo = snapshot(); m_hasUndo = true;
        applySelections();
        m_error.clear(); m_alternatives.clear(); m_conflict = false;
        m_status = QStringLiteral("已应用更改。");
        emit busyChanged(); emit statusChanged(); emit changed(QStringLiteral("inst-a"));
    }

signals:
    void changed(const QString &id);
    void busyChanged();
    void statusChanged();
    void retranslated();
    void cancelled();

private:
    void reset()
    {
        m_state.clear();
        m_state.insert(QStringLiteral("name"), QStringLiteral("Alpha"));
        m_state.insert(QStringLiteral("minecraft"), QStringLiteral("1.20.1"));
        m_state.insert(QStringLiteral("lwjgl"), QStringLiteral("3.3.3"));
        m_state.insert(QStringLiteral("loaderFamily"), QStringLiteral("fabric"));
        m_state.insert(QStringLiteral("loaderVersion"), QStringLiteral("0.15.11"));
        m_state.insert(QStringLiteral("optiFine"), QString());
        m_state.insert(QStringLiteral("replacement"), QString());
        m_state.insert(QStringLiteral("patches"), QStringList{QStringLiteral("file:///tmp/game/patches/perf.jar"), QStringLiteral("file:///tmp/game/patches/fix.jar")});
        m_state.insert(QStringLiteral("versionDirectory"), QStringLiteral("/tmp/game/versions/1.20.1"));
        m_state.insert(QStringLiteral("instanceDirectory"), QStringLiteral("/tmp/game/instances/inst-a/.minecraft"));
        m_state.insert(QStringLiteral("librariesDirectory"), QStringLiteral("/tmp/game/libraries"));
        m_disabled.clear();
        m_hasUndo = false;
        m_busy = false; m_activeId.clear(); m_error.clear(); m_status.clear();
        m_alternatives.clear(); m_conflict = false; m_noAlternatives = false;
        m_actionConflict = false; m_actionConflictWithAlternatives = true;
        m_asyncApply = false; m_asyncPending = false;
    }

    Snapshot snapshot() const { Snapshot s; s.state = m_state; s.disabled = m_disabled; return s; }

    bool fail(const QString &message)
    {
        m_error = message;
        m_errorOwner = m_actor;
        emit statusChanged();
        return false;
    }
    // 稳定键失败：快照保留 key+args，切语言后 messageText(token) 重渲染。
    bool failKey(const QString &key, const QVariantList &args = {})
    {
        m_errorToken = retainKey(key, args);
        m_error = i18n::message(key, args).render();
        m_errorOwner = m_actor;
        emit statusChanged();
        return false;
    }
    QVariantMap snapshotText(qint64 token, const QString &text) const
    {
        if (token == 0 || text.isEmpty()) return {};
        return {{QStringLiteral("token"), token}, {QStringLiteral("text"), text}};
    }
    qint64 retainKey(const QString &key, const QVariantList &args = {})
    {
        RetainedText record;
        record.key = key;
        record.args = args;
        record.keyed = true;
        const qint64 token = m_nextToken++;
        m_retained.insert(token, record);
        while (m_retained.size() > 128) m_retained.erase(m_retained.begin());
        return token;
    }
    bool done(const QString &statusText)
    {
        m_error.clear(); m_errorOwner.clear(); m_status = statusText; m_statusOwner = m_actor;
        emit statusChanged();
        emit changed(QStringLiteral("inst-a"));
        return true;
    }

    bool rowExists(const QString &key) const
    {
        if (key == QStringLiteral("minecraft") || key == QStringLiteral("lwjgl")) return true;
        const QString family = m_state.value(QStringLiteral("loaderFamily")).toString();
        if (key == QStringLiteral("loader")) return family != QStringLiteral("none");
        if (key == QStringLiteral("optifine")) return !m_state.value(QStringLiteral("optiFine")).toString().isEmpty();
        if (key == QStringLiteral("replacement")) return !m_state.value(QStringLiteral("replacement")).toString().isEmpty();
        if (key.startsWith(QStringLiteral("patch:"))) {
            const int index = key.mid(6).toInt();
            return index >= 0 && index < m_state.value(QStringLiteral("patches")).toStringList().size();
        }
        return false;
    }

    QVariantList actionConflictAlternatives() const
    {
        QVariantList list;
        { QVariantMap m;
          m.insert(QStringLiteral("title"), QStringLiteral("禁用 OptiFine HD U I6，保留 Forge 47.2.0"));
          m.insert(QStringLiteral("description"), QStringLiteral("Forge 47.2.0 不搭配 OptiFine 时可正常启用；选择后会先进入安装面板，仍需点击「安装并应用」。"));
          list << m; }
        { QVariantMap m;
          m.insert(QStringLiteral("title"), QStringLiteral("换成 Fabric Loader 0.15.11，保留 OptiFine HD U I6"));
          m.insert(QStringLiteral("description"), QStringLiteral("Fabric Loader 0.15.11 与 OptiFine HD U I6 的组合已核对兼容（需要对应的本地 OptiFine 安装包）。"));
          list << m; }
        return list;
    }

    void applySelections()
    {
        const QString family = m_installer->loaderFamily();
        const bool of = m_installer->optiFineEnabled();
        const QString ofBuild = m_installer->optiFineBuild();
        const QString version = m_installer->selectedVersionId();
        if (!version.isEmpty()) m_state.insert(QStringLiteral("minecraft"), version);
        m_state.insert(QStringLiteral("loaderFamily"), family);
        m_state.insert(QStringLiteral("loaderVersion"), family == QStringLiteral("none") ? QString() : m_installer->loaderBuild());
        m_state.insert(QStringLiteral("optiFine"), of ? ofBuild : QString());
        m_disabled.remove(QStringLiteral("loader"));
        m_disabled.remove(QStringLiteral("optifine"));
    }

    bool applyNow()
    {
        const QString family = m_installer->loaderFamily();
        const bool of = m_installer->optiFineEnabled();
        const QString ofBuild = m_installer->optiFineBuild();
        if (family == QStringLiteral("forge") && of && ofBuild == QStringLiteral("HD_U_I6")) {
            if (m_stableMessages) {
                m_errorToken = retainKey(QStringLiteral("components.error.optifine_loader_no_compat"),
                                         QVariantList{QStringLiteral("HD_U_I6"), QStringLiteral("Forge")});
                m_error = i18n::message(QStringLiteral("components.error.optifine_loader_no_compat"),
                                        QVariantList{QStringLiteral("HD_U_I6"), QStringLiteral("Forge")}).render();
            } else {
                m_error = QStringLiteral("Forge 与 OptiFine HD U I6 不兼容（无法证明兼容）：请换成兼容版本或调整选择后再应用。");
            }
            m_errorOwner = m_actor;
            m_conflict = true; m_alternatives.clear(); m_alternativesOwner.clear();
            emit statusChanged();
            return false;
        }
        if (of && m_installer->optiFinePackagePath().isEmpty()) {
            m_error = QStringLiteral("已启用 OptiFine，但尚未选择本地安装包；请选择本地安装包或改为「不安装 OptiFine」。");
            m_errorOwner = m_actor;
            m_conflict = false; m_alternatives.clear(); m_alternativesOwner.clear();
            emit statusChanged();
            return false;
        }
        m_undo = snapshot(); m_hasUndo = true;
        applySelections();
        m_error.clear(); m_errorOwner.clear(); m_errorToken = 0; m_alternatives.clear(); m_conflict = false;
        if (m_stableMessages) {
            const QVariantList args{QStringLiteral("Minecraft ") + m_state.value(QStringLiteral("minecraft")).toString()};
            m_statusToken = retainKey(QStringLiteral("components.status.components_applied"), args);
            m_status = i18n::message(QStringLiteral("components.status.components_applied"), args).render();
        } else {
            m_status = QStringLiteral("已应用更改。");
        }
        m_statusOwner = m_actor;
        emit statusChanged();
        emit changed(QStringLiteral("inst-a"));
        return true;
    }

    QVariantMap m_state;
    QSet<QString> m_disabled;
    Snapshot m_undo;
    bool m_hasUndo = false;
    bool m_busy = false;
    QString m_activeId;
    QString m_error;
    QString m_status;
    QVariantList m_alternatives;
    QString m_errorOwner;
    QString m_statusOwner;
    QString m_alternativesOwner;
    QString m_conflictOwner;
    QString m_conflictReason;
    QString m_actor;
    struct RetainedText { QString key; QVariantList args; QString raw; bool keyed = false; };
    QMap<qint64, RetainedText> m_retained;
    qint64 m_nextToken = 1;
    qint64 m_errorToken = 0;
    qint64 m_statusToken = 0;
    qint64 m_conflictToken = 0;
    bool m_stableMessages = false;
    bool m_conflict = false;
    bool m_noAlternatives = false;
    bool m_actionConflict = false;
    bool m_actionConflictWithAlternatives = true;
    bool m_asyncApply = false;
    bool m_asyncPending = false;
    FakeInstaller *m_installer = nullptr;
    QList<Call> m_actions;
    int m_beginCount = 0;
    int m_applyCount = 0;
    int m_endInstallCount = 0;
    int m_endInstallAttempts = 0;
    int m_offerCount = 0;
    int m_chooseCount = 0;
    int m_cancelCount = 0;
    int m_reloadCount = 0;
    int m_openGameCount = 0;
    int m_openLibrariesCount = 0;
    int m_repairCount = 0;
};

// ---------------- 旧的 legacy 上下文（无 manager 时走 instanceDetails / instanceFiles） ----------------
class FakeInstances : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString runningInstanceId READ runningInstanceId NOTIFY instancesChanged)
    Q_PROPERTY(bool running READ running NOTIFY instancesChanged)
    Q_PROPERTY(QString currentInstanceId READ currentInstanceId NOTIFY instancesChanged)
    Q_PROPERTY(QString launchState READ launchState NOTIFY instancesChanged)
public:
    QString runningInstanceId() const { return m_runningInstanceId; }
    bool running() const { return m_runningInstanceId.size() > 0; }
    QString currentInstanceId() const { return QStringLiteral("inst-a"); }
    QString launchState() const { return m_launchState; }
    // 运行/准备启动状态由测试驱动；instancesChanged 让分区重新计算 gameRunning/launchBlocked。
    void setRunningInstanceId(const QString &id)
    {
        if (m_runningInstanceId == id) return;
        m_runningInstanceId = id;
        emit instancesChanged();
    }
    void setLaunchState(const QString &state)
    {
        if (m_launchState == state) return;
        m_launchState = state;
        emit instancesChanged();
    }
    void clearRunning()
    {
        m_runningInstanceId.clear();
        m_launchState.clear();
        emit instancesChanged();
    }
    Q_INVOKABLE QVariantMap instanceDetails(const QString &id) const
    {
        QVariantMap m;
        if (id != QStringLiteral("inst-a")) return m;
        m.insert(QStringLiteral("id"), id);
        m.insert(QStringLiteral("name"), QStringLiteral("Alpha"));
        m.insert(QStringLiteral("group"), QStringLiteral("生存"));
        m.insert(QStringLiteral("icon"), QStringLiteral("package-x-generic"));
        m.insert(QStringLiteral("gameVersion"), QStringLiteral("1.20.1"));
        m.insert(QStringLiteral("loaderText"), QStringLiteral("Fabric 0.15.11"));
        m.insert(QStringLiteral("versionDirectory"), QStringLiteral("/tmp/game/versions/1.20.1"));
        m.insert(QStringLiteral("directory"), QStringLiteral("/tmp/game/instances/inst-a"));
        m.insert(QStringLiteral("javaText"), QStringLiteral("Java 17"));
        m.insert(QStringLiteral("javaChoice"), QStringLiteral("auto"));
        return m;
    }
signals:
    void instancesChanged();
private:
    QString m_runningInstanceId;
    QString m_launchState;
};

class FakeFiles : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)
public:
    QString lastError() const { return QString(); }
    Q_INVOKABLE bool openVersionFolder(const QString &) { ++m_versionOpenCount; return true; }
    Q_INVOKABLE bool openFolder(const QString &, const QString &) { ++m_folderOpenCount; return true; }
    int versionOpenCount() const { return m_versionOpenCount; }
    int folderOpenCount() const { return m_folderOpenCount; }
signals:
    void lastErrorChanged();
private:
    int m_versionOpenCount = 0;
    int m_folderOpenCount = 0;
};

class VersionPaneFixture {
public:
    explicit VersionPaneFixture(bool withManager, bool withLegacy = true)
    {
        manager.setInstaller(&installer);
        if (withLegacy) {
            engine.rootContext()->setContextProperty(QStringLiteral("instances"), &instances);
            engine.rootContext()->setContextProperty(QStringLiteral("instanceFiles"), &files);
        }
        if (withManager) {
            engine.rootContext()->setContextProperty(QStringLiteral("versionManager"), &manager);
            engine.rootContext()->setContextProperty(QStringLiteral("versionInstaller"), &installer);
        }
        // 与 main.cpp 一致：注入 i18n 上下文并把 languageChanged 转发给引擎重译 qsTrId。
        I18n *i18nContext = I18n::instance();
        engine.rootContext()->setContextProperty(QStringLiteral("i18n"), i18nContext);
        languageConnection = QObject::connect(i18nContext, &I18n::languageChanged, &engine, [this] {
            engine.retranslate();
        });
        warningsConnection = QObject::connect(&engine, &QQmlEngine::warnings, [this](const QList<QQmlError> &list) {
            for (const QQmlError &e : list) warnings << e.toString();
        });
    }

    // 顶层窗口由 QQmlComponent::create() 创建，但组件/引擎都不负责销毁它。
    // 必须在 engine 和 warnings 仍存活时显式关闭并销毁，否则残留窗口会在后续事件循环中
    // 请求 polish（Kirigami 样式会访问已析构引擎的全局数据）。手动销毁窗口的用例由
    // QPointer 置空，因此这里不会双删；deleteLater 尚未送达时也在此立即销毁一次。
    ~VersionPaneFixture()
    {
        if (win) {
            win->close();
            delete win.data();
        }
        QObject::disconnect(languageConnection);
        QObject::disconnect(warningsConnection);
        component.reset();
    }

    bool load(int width = 1180, int height = 900)
    {
        const QString path = QFINDTESTDATA("versionpane_harness.qml");
        if (path.isEmpty()) return false;
        component.reset(new QQmlComponent(&engine, QUrl::fromLocalFile(path)));
        if (component->status() != QQmlComponent::Ready) {
            for (const QQmlError &e : component->errors()) qWarning().noquote() << e.toString();
            return false;
        }
        QObject *obj = component->create();
        win = qobject_cast<QQuickWindow *>(obj);
        if (!win) {
            delete obj;
            return false;
        }
        win->resize(width, height);
        win->show();
        QTest::qWait(120);
        return true;
    }

    QQuickItem *content() const { return win ? win->contentItem() : nullptr; }
    QQuickItem *item(const QString &name) const { return findItem(content(), name); }
    QObject *object(const QString &name) const { return findObject(win.data(), name); }
    QQuickItem *pane() const { return item(QStringLiteral("instancePane-version")); }
    QString itemText(const QString &name) const { QQuickItem *i = item(name); return i ? i->property("text").toString() : QString(); }
    bool itemEnabled(const QString &name) const { QQuickItem *i = item(name); return i && i->isEnabled(); }

    void assertNoWarnings()
    {
        QVERIFY2(warnings.isEmpty(), qPrintable(QStringLiteral("QML warnings:\n") + warnings.join(QStringLiteral("\n"))));
    }

    FakeInstances instances;
    FakeFiles files;
    FakeInstaller installer;
    FakeManager manager;
    QQmlEngine engine;
    QScopedPointer<QQmlComponent> component;
    QPointer<QQuickWindow> win;
    QStringList warnings;
    QMetaObject::Connection warningsConnection;
    QMetaObject::Connection languageConnection;
};

void clickItem(QQuickWindow *win, QQuickItem *item)
{
    if (!item) { QTest::qFail("clickItem: item is null", __FILE__, __LINE__); return; }
    QTest::qWait(30);
    QCoreApplication::processEvents();
    if (!item->isVisible() || !item->isEnabled()) {
        const QString msg = QStringLiteral("clickItem: not clickable: ") + item->objectName()
                            + QStringLiteral(" visible=") + (item->isVisible() ? "1" : "0")
                            + QStringLiteral(" enabled=") + (item->isEnabled() ? "1" : "0");
        QTest::qFail(qPrintable(msg), __FILE__, __LINE__);
        return;
    }
    QTest::mouseClick(win, Qt::LeftButton, Qt::NoModifier, sceneCenter(item));
    QTest::qWait(60);
    QCoreApplication::processEvents();
}

QQuickItem *findItemByOccurrence(QQuickItem *root, const QString &name, int occurrence)
{
    int seen = 0;
    std::function<QQuickItem *(QQuickItem *)> walk = [&](QQuickItem *item) -> QQuickItem * {
        if (!item) return nullptr;
        if (item->objectName() == name) {
            if (seen == occurrence) return item;
            ++seen;
        }
        const auto children = item->childItems();
        for (QQuickItem *child : children) {
            if (QQuickItem *found = walk(child)) return found;
        }
        return nullptr;
    };
    return walk(root);
}

void clickName(VersionPaneFixture &fx, const QString &name, int occurrence = 0)
{
    QQuickItem *target = findItemByOccurrence(fx.content(), name, occurrence);
    if (!target) { QTest::qFail(qPrintable(QStringLiteral("missing item: ") + name), __FILE__, __LINE__); return; }
    clickItem(fx.win.data(), target);
}

void clickObject(VersionPaneFixture &fx, const QString &name)
{
    QQuickItem *item = fx.item(name);
    if (!item) { QTest::qFail(qPrintable(QStringLiteral("missing item: ") + name), __FILE__, __LINE__); return; }
    clickItem(fx.win.data(), item);
}

} // namespace

class VersionPaneTests : public QObject {
    Q_OBJECT

private slots:
    void legacyFallbackWithoutManager();
    void compactLayoutAt740x580();
    void rowsSelectionAndActions();
    void changeVersionInstallFlow();
    void loaderOptiFineModesAndLocalVersion();
    void conflictWithoutAlternatives();
    void asyncApplyAndCancel();
    void foreignSessionGuard();
    void actionConflictOffersCompatibleAlternative();
    void actionConflictUnprovableKeepsState();
    void conflictOwnerIsolationAcrossPanes();
    void runningAndPreparingDisableVersionModification();
    void runningTargetBlocksInstallPanelModification();
    void foreignSessionInPanelBlocksCancelAndRelease();
    void leavingVersionPaneReleasesSessionAndAllowsNextInstance();
    void closingInstanceWindowReleasesOwnSession();
    void destroyingPaneNeverReleasesForeignSession();
    void destroyedManagerIsNotTouchedOnDestruction();
    void languageSwitchRetranslatesFailureMessagesPreservingState();

private slots:
    void cleanup();
};

// 每个用例结束后核对：窗口应在引擎析构前销毁，不留下可见或隐藏的顶层窗口。
void VersionPaneTests::cleanup()
{
    QCoreApplication::processEvents();
    QStringList residual;
    const QList<QWindow *> windows = QGuiApplication::topLevelWindows();
    for (QWindow *w : windows) {
        if (w->isVisible() || qobject_cast<QQuickWindow *>(w)) {
            residual << QStringLiteral("%1 (%2, visible=%3)").arg(w->objectName(),
                        QString::fromLatin1(w->metaObject()->className()),
                        w->isVisible() ? QStringLiteral("1") : QStringLiteral("0"));
        }
    }
    QVERIFY2(residual.isEmpty(), qPrintable(QStringLiteral("residual top-level windows: ") + residual.join(QStringLiteral(", "))));
    QCoreApplication::processEvents();
}

// 没有 versionManager 上下文时：旧详情/打开目录/导出/刷新仍工作，行操作置灰并给出原因。
void VersionPaneTests::legacyFallbackWithoutManager()
{
    VersionPaneFixture fx(false);
    QVERIFY2(fx.load(740, 580), "harness load failed");
    QVERIFY(fx.win && fx.win->isVisible());
    QQuickItem *pane = fx.pane();
    QVERIFY2(pane, "instancePane-version missing");
    QTRY_COMPARE(fx.itemText("versionNameValue"), QStringLiteral("Alpha"));
    QCOMPARE(fx.itemText("versionGameValue"), QStringLiteral("1.20.1"));
    QCOMPARE(fx.itemText("versionLoaderValue"), QStringLiteral("Fabric 0.15.11"));
    QCOMPARE(fx.itemText("versionJavaValue"), QStringLiteral("Java 17"));
    QCOMPARE(fx.itemText("versionDirectoryValue"), QStringLiteral("/tmp/game/versions/1.20.1"));
    QCOMPARE(fx.itemText("versionInstanceDirectoryValue"), QStringLiteral("/tmp/game/instances/inst-a"));
    QVERIFY(fx.item("versionPaneHeading"));
    QCOMPARE(fx.itemText("versionPaneHeading"), QStringLiteral("版本"));

    QVERIFY(fx.item("versionListEmptyLabel") && fx.item("versionListEmptyLabel")->isVisible());
    QVERIFY(fx.itemText("versionListEmptyLabel").contains(QStringLiteral("版本管理不可用")));
    const QStringList disabledButtons = {QStringLiteral("versionChangeButton"), QStringLiteral("versionMoveUpButton"),
        QStringLiteral("versionMoveDownButton"), QStringLiteral("versionDeleteButton"), QStringLiteral("versionRollbackButton"),
        QStringLiteral("versionInstallLoaderButton"), QStringLiteral("versionManageOptiFineButton"),
        QStringLiteral("versionAddToJarButton"), QStringLiteral("versionReplaceJarButton"),
        QStringLiteral("versionOpenGameButton"), QStringLiteral("versionOpenLibrariesButton"),
        QStringLiteral("versionReloadButton"), QStringLiteral("versionDownloadAllButton")};
    for (const QString &name : disabledButtons) {
        QVERIFY2(fx.item(name), qPrintable("missing action button: " + name));
        QVERIFY2(!fx.itemEnabled(name), qPrintable(name + " should be disabled without versionManager"));
    }
    QVERIFY(fx.itemText("versionActionHintLabel").contains(QStringLiteral("版本管理不可用")));

    clickObject(fx, "instanceVersionExportButton");
    QTRY_COMPARE(fx.win->property("exportCount").toInt(), 1);
    clickObject(fx, "instanceVersionRefreshButton");
    QCOMPARE(fx.itemText("versionNameValue"), QStringLiteral("Alpha"));
    clickObject(fx, "instanceOpenVersionDirButton");
    QTRY_COMPARE(fx.files.versionOpenCount(), 1);
    clickObject(fx, "instanceOpenInstanceDirButton");
    QTRY_COMPARE(fx.files.folderOpenCount(), 1);

    for (const QString &name : {QStringLiteral("instancePane-version"), QStringLiteral("instanceVersionRefreshButton"),
                                QStringLiteral("versionNameValue"), QStringLiteral("versionGameValue"),
                                QStringLiteral("versionLoaderValue"), QStringLiteral("versionJavaValue"),
                                QStringLiteral("versionDirectoryValue"), QStringLiteral("versionInstanceDirectoryValue"),
                                QStringLiteral("instanceOpenVersionDirButton"), QStringLiteral("instanceOpenInstanceDirButton"),
                                QStringLiteral("instanceVersionExportButton"), QStringLiteral("versionStatusLabel")}) {
        QVERIFY2(fx.object(name), qPrintable(QStringLiteral("missing objectName: ") + name));
    }
    fx.assertNoWarnings();
}

// 740×580 管理窗：分区在真实可用空间内不溢出；搜索在左下；右侧操作区可滚动到底。
void VersionPaneTests::compactLayoutAt740x580()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(740, 580), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);
    QTest::qWait(80);

    const QRectF paneRect = sceneRect(pane);
    const QRectF windowRect(0, 0, fx.win->width(), fx.win->height());
    QVERIFY2(paneRect.width() > 380 && paneRect.width() < windowRect.width(),
             qPrintable(QStringLiteral("pane width=") + QString::number(paneRect.width())));
    QVERIFY2(windowRect.contains(paneRect), "pane must fit inside 740x580 window");

    QQuickItem *listCard = fx.item("versionListCard");
    QQuickItem *list = fx.item("versionComponentList");
    QQuickItem *search = fx.item("versionSearchField");
    QQuickItem *details = fx.item("versionDetailsCard");
    QQuickItem *actionsColumn = fx.item("versionActionsColumn");
    QQuickItem *actionsScroll = fx.item("versionActionsScroll");
    QQuickItem *hint = fx.item("versionActionHintLabel");
    QVERIFY(listCard && list && search && details && actionsColumn && actionsScroll && hint);
    const QRectF listRect = sceneRect(listCard);
    const QRectF searchRect = sceneRect(search);
    const QRectF actionsRect = sceneRect(actionsColumn);
    const QRectF paneScene = sceneRect(pane);
    QVERIFY2(listRect.width() >= 180, qPrintable(QStringLiteral("list width=") + QString::number(listRect.width())));
    QVERIFY2(listRect.height() >= 110, qPrintable(QStringLiteral("list height=") + QString::number(listRect.height())));
    QVERIFY2(actionsRect.width() >= 150 && actionsRect.width() <= 260, qPrintable(QStringLiteral("actions width=") + QString::number(actionsRect.width())));
    QVERIFY2(listRect.right() <= actionsRect.left() + 1, "list and action column must not overlap");
    QVERIFY2(actionsRect.right() <= paneScene.right() + 1, "action column must stay inside pane");
    QVERIFY2(details->isVisible() && sceneRect(details).bottom() <= paneScene.bottom() + 1, "details card must stay inside pane");
    QVERIFY2(details->isVisible() && sceneRect(details).top() >= listRect.bottom() - 1, "details card below list area");
    QVERIFY2(searchRect.top() >= listRect.bottom() - 1, "search field should be below the list (bottom-left)");
    QVERIFY2(qAbs(searchRect.left() - listRect.left()) <= 4, "search field should align to the left edge");
    QVERIFY2(searchRect.bottom() <= paneScene.bottom() + 1, "search field must stay inside pane");
    QQuickItem *minecraftRow = fx.item("versionRow-minecraft");
    QVERIFY(minecraftRow && minecraftRow->isVisible());
    QVERIFY(fx.item("versionRowToggle-minecraft"));

    const QStringList buttons = {QStringLiteral("versionChangeButton"), QStringLiteral("versionMoveUpButton"),
        QStringLiteral("versionMoveDownButton"), QStringLiteral("versionDeleteButton"), QStringLiteral("versionRollbackButton"),
        QStringLiteral("versionInstallLoaderButton"), QStringLiteral("versionManageOptiFineButton"),
        QStringLiteral("versionAddToJarButton"), QStringLiteral("versionReplaceJarButton"),
        QStringLiteral("versionOpenGameButton"), QStringLiteral("versionOpenLibrariesButton"),
        QStringLiteral("versionReloadButton"), QStringLiteral("versionDownloadAllButton")};
    for (const QString &name : buttons) {
        QQuickItem *button = fx.item(name);
        QVERIFY2(button, qPrintable("missing action button: " + name));
        QVERIFY2(button->width() <= actionsRect.width() + 1, qPrintable(name + " wider than action column"));
        QVERIFY2(button->width() >= 100, qPrintable(name + " too narrow"));
    }
    QQuickItem *flick = actionsScroll->property("contentItem").value<QQuickItem *>();
    QVERIFY2(flick, "actions ScrollView should expose contentItem (Flickable)");
    const qreal contentHeight = flick->property("contentHeight").toReal();
    QVERIFY2(contentHeight > flick->height() + 20,
             qPrintable(QStringLiteral("actions should scroll at 740x580: content=") + QString::number(contentHeight) + " viewport=" + QString::number(flick->height())));
    QQuickItem *last = fx.item("versionDownloadAllButton");
    QVERIFY(last);
    flick->setProperty("contentY", contentHeight - flick->height());
    QTest::qWait(80);
    const QRectF scrollScene = sceneRect(actionsScroll);
    const QRectF lastScene = sceneRect(last);
    QVERIFY2(scrollScene.contains(lastScene.center()), "last action button should be reachable by scrolling");
    QVERIFY(last->isVisible() && last->isEnabled());
    QVERIFY(hint->isVisible());
    const QString hintText = hint->property("text").toString();
    QVERIFY2(hintText.contains(QStringLiteral("已选择")) || hintText.contains(QStringLiteral("在左侧选择")), qPrintable(hintText));
    fx.assertNoWarnings();
}

// 行操作：选择/复选框/上下移/删除/回滚/LWJGL 切换/补丁与替换/打开目录/重载/全部下载/搜索/失败原因。
void VersionPaneTests::rowsSelectionAndActions()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);
    QTest::qWait(80);

    // 默认选中 Minecraft 行；基础组件与必要 LWJGL 不可删除、不可停用。
    QCOMPARE(pane->property("selectedKey").toString(), QStringLiteral("minecraft"));
    // 行结构与真实 manager 一致：loader/optifine/replacement 行始终存在（未安装/未设置时不可操作）。
    QVERIFY(fx.item("versionRow-loader") && fx.item("versionRow-optifine") && fx.item("versionRow-replacement"));
    QVERIFY(fx.item("versionRow-patch:0") && fx.item("versionRow-patch:1"));
    QCOMPARE(fx.itemText("versionRowName-minecraft"), QStringLiteral("Minecraft"));
    QCOMPARE(fx.itemText("versionRowVersion-minecraft"), QStringLiteral("1.20.1"));
    QVERIFY(fx.itemText("versionRowStatus-minecraft").contains(QStringLiteral("不能禁用或删除")));
    QCOMPARE(fx.itemText("versionRowName-loader"), QStringLiteral("模组加载器"));
    QCOMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Fabric Loader 0.15.11"));
    QCOMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("未安装"));
    QVERIFY(!fx.item("versionRowToggle-optifine")->isEnabled());
    QCOMPARE(fx.itemText("versionRowVersion-replacement"), QStringLiteral("未设置"));
    QVERIFY(!fx.item("versionRowToggle-replacement")->isEnabled());
    QCOMPARE(fx.itemText("versionRowName-patch:0"), QStringLiteral("补丁 1"));
    QCOMPARE(fx.itemText("versionRowVersion-patch:0"), QStringLiteral("SHA256 perf.jar"));
    QCOMPARE(fx.itemText("versionRowVersion-patch:1"), QStringLiteral("SHA256 fix.jar"));
    QVERIFY(fx.itemText("versionRowStatus-patch:0").contains(QStringLiteral("后列出的补丁优先")));
    QCOMPARE(fx.item("versionRowToggle-minecraft")->property("checked").toBool(), true);
    QVERIFY2(!fx.item("versionRowToggle-minecraft")->isEnabled(), "minecraft checkbox must be disabled");
    QVERIFY(fx.item("versionRowToggle-loader")->isEnabled());
    QVERIFY(!fx.itemEnabled("versionDeleteButton"));
    QVERIFY(!fx.itemEnabled("versionMoveUpButton"));
    QVERIFY(!fx.itemEnabled("versionMoveDownButton"));
    QVERIFY2(pane->property("deleteReason").toString().contains(QStringLiteral("不可删除")), qPrintable(pane->property("deleteReason").toString()));
    QVERIFY(fx.itemEnabled("versionRollbackButton") == false);
    QVERIFY(fx.itemEnabled("versionChangeButton"));
    QVERIFY(fx.itemEnabled("versionAddToJarButton"));
    QVERIFY(fx.itemEnabled("versionReplaceJarButton"));

    // LWJGL 行：删除禁用并说明；行内下拉真实绑定 info.lwjglChoices。
    clickName(fx, "versionRow-lwjgl");
    QTRY_COMPARE(pane->property("selectedKey").toString(), QStringLiteral("lwjgl"));
    QVERIFY(!fx.itemEnabled("versionDeleteButton"));
    QVERIFY2(pane->property("deleteReason").toString().contains(QStringLiteral("LWJGL")), qPrintable(pane->property("deleteReason").toString()));
    QVERIFY(fx.itemText("versionActionHintLabel").contains(QStringLiteral("LWJGL")));
    QQuickItem *lwjglCombo = fx.item("versionLwjglCombo");
    QVERIFY2(lwjglCombo && lwjglCombo->isVisible(), "lwjgl combo should be visible");
    QCOMPARE(lwjglCombo->property("count").toInt(), 4); // 自动选择 + 3 个候选
    QCOMPARE(lwjglCombo->property("currentIndex").toInt(), 2); // 3.3.3
    const bool lwjglOk = call1(pane, "chooseLwjgl", QStringLiteral("3.4.3")).toBool();
    QVERIFY2(lwjglOk, "chooseLwjgl should succeed");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("lwjgl"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("lwjgl"));
    QCOMPARE(fx.manager.lastAction().value, QStringLiteral("3.4.3"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-lwjgl"), QStringLiteral("3.4.3"));
    // 行数据变化会重建委托：按 objectName 重新查找，避免持有已销毁项。
    QTRY_VERIFY(fx.item("versionLwjglCombo") != nullptr);
    QTRY_COMPARE(fx.item("versionLwjglCombo")->property("currentIndex").toInt(), 1);
    QVERIFY(fx.itemText("versionActionHintLabel").contains(QStringLiteral("已选择「LWJGL」")));

    // 补丁排序：后者优先；上移/下移真实调用 action 并刷新行。
    clickName(fx, "versionRow-patch:1");
    QTRY_COMPARE(pane->property("selectedKey").toString(), QStringLiteral("patch:1"));
    QVERIFY(fx.itemEnabled("versionMoveUpButton"));
    QVERIFY(!fx.itemEnabled("versionMoveDownButton"));
    clickObject(fx, "versionMoveUpButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("up"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("patch:1"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-patch:0"), QStringLiteral("SHA256 fix.jar"));
    QCOMPARE(fx.itemText("versionRowVersion-patch:1"), QStringLiteral("SHA256 perf.jar"));
    QCOMPARE(pane->property("selectedKey").toString(), QStringLiteral("patch:1"));
    clickName(fx, "versionRow-patch:0");
    QTRY_COMPARE(pane->property("selectedKey").toString(), QStringLiteral("patch:0"));
    QVERIFY(fx.itemEnabled("versionMoveDownButton"));
    clickObject(fx, "versionMoveDownButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("down"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("patch:0"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-patch:0"), QStringLiteral("SHA256 perf.jar"));
    QCOMPARE(fx.itemText("versionRowVersion-patch:1"), QStringLiteral("SHA256 fix.jar"));

    // 复选框：停用/启用加载器（只影响本实例；绑定随 changed 刷新）。
    QQuickItem *loaderToggle = fx.item("versionRowToggle-loader");
    QVERIFY(loaderToggle && loaderToggle->isEnabled());
    clickItem(fx.win.data(), loaderToggle);
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("toggle"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("loader"));
    QTRY_COMPARE(fx.item("versionRowToggle-loader")->property("checked").toBool(), false);
    clickItem(fx.win.data(), fx.item("versionRowToggle-loader"));
    QTRY_COMPARE(fx.item("versionRowToggle-loader")->property("checked").toBool(), true);

    // 删除加载器 → 行消失；回滚恢复上次成功变更并禁用回滚按钮。
    clickName(fx, "versionRow-loader");
    QTRY_COMPARE(pane->property("selectedKey").toString(), QStringLiteral("loader"));
    QVERIFY(fx.itemEnabled("versionDeleteButton"));
    clickObject(fx, "versionDeleteButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("remove"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("loader"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("未安装"));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("none"));
    QVERIFY(!fx.item("versionRowToggle-loader")->isEnabled());
    QVERIFY(fx.itemEnabled("versionRollbackButton"));
    clickObject(fx, "versionRollbackButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("rollback"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Fabric Loader 0.15.11"));
    QVERIFY(fx.item("versionRowToggle-loader")->isEnabled());
    QCOMPARE(fx.itemText("versionRowVersion-lwjgl"), QStringLiteral("3.4.3"));
    QVERIFY(!fx.itemEnabled("versionRollbackButton"));
    QVERIFY(fx.itemText("versionStatusLabel").contains(QStringLiteral("已回滚")));

    // 新增补丁 / 替换 Minecraft.jar：value 为本地 file URL，key 约定分别为空串 / replacement。
    const bool patchOk = call2(pane, "applyLocalFile", QStringLiteral("patch"), QStringLiteral("file:///tmp/game/patches/new.jar")).toBool();
    QVERIFY2(patchOk, "applyLocalFile patch should succeed");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("patch"));
    QCOMPARE(fx.manager.lastAction().key, QString());
    QCOMPARE(fx.manager.lastAction().value, QStringLiteral("file:///tmp/game/patches/new.jar"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-patch:2"), QStringLiteral("SHA256 new.jar"));
    QVERIFY(fx.itemText("versionStatusLabel").contains(QStringLiteral("补丁")));
    const bool replaceOk = call2(pane, "applyLocalFile", QStringLiteral("replace"), QStringLiteral("file:///tmp/game/replacements/custom.jar")).toBool();
    QVERIFY2(replaceOk, "applyLocalFile replace should succeed");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("replace"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("replacement"));
    QCOMPARE(fx.manager.lastAction().value, QStringLiteral("file:///tmp/game/replacements/custom.jar"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-replacement"), QStringLiteral("SHA256 custom.jar"));
    QVERIFY(fx.item("versionRowToggle-replacement")->isEnabled());
    // 本地补丁 / 替换 JAR 的 FileDialog：OpenFile 显式绑定 打开/取消，保留标题与过滤器语义。
    QObject *patchDialog = fx.object("versionPatchFileDialog");
    QObject *replaceDialog = fx.object("versionReplaceFileDialog");
    QVERIFY(patchDialog);
    QVERIFY(replaceDialog);
    QCOMPARE(patchDialog->property("acceptLabel").toString(), QStringLiteral("打开"));
    QCOMPARE(patchDialog->property("rejectLabel").toString(), QStringLiteral("取消"));
    QCOMPARE(patchDialog->property("fileMode").toInt(), 0); // FileDialog.OpenFile
    QCOMPARE(patchDialog->property("title").toString(), QStringLiteral("新增到 Minecraft.jar（选择本地补丁）"));
    QCOMPARE(patchDialog->property("nameFilters").toStringList(),
             (QStringList{QStringLiteral("JAR / ZIP 文件 (*.jar *.zip)"), QStringLiteral("所有文件 (*)")}));
    QCOMPARE(replaceDialog->property("acceptLabel").toString(), QStringLiteral("打开"));
    QCOMPARE(replaceDialog->property("rejectLabel").toString(), QStringLiteral("取消"));
    QCOMPARE(replaceDialog->property("fileMode").toInt(), 0); // FileDialog.OpenFile
    QCOMPARE(replaceDialog->property("title").toString(), QStringLiteral("替换 Minecraft.jar（选择本地 JAR）"));
    QCOMPARE(replaceDialog->property("nameFilters").toStringList(),
             (QStringList{QStringLiteral("JAR 文件 (*.jar)"), QStringLiteral("所有文件 (*)")}));

    // 目录与维护操作：只调用约定 action，不打开真实文件管理器。
    clickObject(fx, "versionOpenGameButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("openGame"));
    QCOMPARE(fx.manager.openGameCount(), 1);
    clickObject(fx, "versionOpenLibrariesButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("openLibraries"));
    QCOMPARE(fx.manager.openLibrariesCount(), 1);
    clickObject(fx, "versionReloadButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("reload"));
    QCOMPARE(fx.manager.reloadCount(), 1);
    QTRY_VERIFY(fx.itemText("versionStatusLabel").contains(QStringLiteral("已重新读取版本组件")));
    clickObject(fx, "versionDownloadAllButton");
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("repair"));
    QCOMPARE(fx.manager.repairCount(), 1);
    QTRY_VERIFY(fx.itemText("versionStatusLabel").contains(QStringLiteral("全部下载")));

    // 失败原因展示：直接调用 runAction 触发控制器拒绝（基础组件不可删除）。
    const bool refused = call3(pane, "runAction", QStringLiteral("remove"), QStringLiteral("minecraft"), QString()).toBool();
    QVERIFY2(!refused, "removing minecraft must be refused");
    QVERIFY2(fx.item("versionStatusLabel")->isVisible(), "failure reason must be visible");
    QVERIFY2(fx.itemText("versionStatusLabel").contains(QStringLiteral("不可删除")), qPrintable(fx.itemText("versionStatusLabel")));
    clickObject(fx, "versionReloadButton");
    QTRY_VERIFY(!fx.itemText("versionStatusLabel").contains(QStringLiteral("不可删除")));

    // 左下搜索：按名称/版本/键过滤，无结果显示空态，清空恢复。
    QQuickItem *search = fx.item("versionSearchField");
    QVERIFY(search);
    search->setProperty("text", QStringLiteral("patch"));
    QTRY_COMPARE(fx.item("versionComponentList")->property("count").toInt(), 3);
    QTRY_COMPARE(fx.itemText("versionSearchCountLabel"), QStringLiteral("3/8"));
    search->setProperty("text", QStringLiteral("zzz"));
    QTRY_COMPARE(fx.item("versionComponentList")->property("count").toInt(), 0);
    QTRY_VERIFY(fx.item("versionListEmptyLabel")->isVisible());
    QVERIFY(fx.itemText("versionListEmptyLabel").contains(QStringLiteral("没有匹配")));
    search->setProperty("text", QString());
    QTRY_COMPARE(fx.item("versionComponentList")->property("count").toInt(), 8);
    QTRY_VERIFY(!fx.item("versionListEmptyLabel")->isVisible() || !fx.item("versionListEmptyLabel")->property("visible").toBool());
    fx.assertNoWarnings();
}

// 更改版本：本地版本 + 官方清单 + 加载器族/构建 + OptiFine 发行版/本地包/官网；冲突先说明原因，
// 「换成兼容版本」只调整选择，仍需显式点击「安装并应用」；返回即释放安装会话。
void VersionPaneTests::changeVersionInstallFlow()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);

    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QQuickItem *panel = fx.item("versionInstallPanel");
    QVERIFY(panel && panel->isVisible());
    QCOMPARE(fx.manager.beginCount(), 1);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QTRY_COMPARE(fx.itemText("versionInstallTitle"), QStringLiteral("更改版本"));
    QVERIFY(fx.item("versionInstallVersionSection") && fx.item("versionInstallVersionSection")->isVisible());
    QVERIFY(fx.item("versionInstallLoaderSection") && fx.item("versionInstallLoaderSection")->isVisible());
    QVERIFY(fx.item("versionInstallOptiFineSection") && fx.item("versionInstallOptiFineSection")->isVisible());
    QVERIFY(!fx.item("versionInstallSummary")->isVisible());
    // beginInstall 已按目标实例载入当前版本/加载器/OptiFine 选择。
    QTRY_COMPARE(fx.item("versionInstallLoaderFamilyCombo")->property("currentIndex").toInt(), 1);
    QCOMPARE(fx.installer.selectedVersionId(), QStringLiteral("1.20.1"));
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));

    // 本地已有版本清单（来自 info.localVersions）。
    QVERIFY(fx.item("versionLocalVersionsBox") && fx.item("versionLocalVersionsBox")->isVisible());
    QVERIFY(fx.item("versionLocalVersionRow-0") && fx.item("versionLocalVersionRow-1"));
    QVERIFY(fx.itemText("versionLocalVersionTitle-0").contains(QStringLiteral("1.19.4")));
    QVERIFY(fx.itemText("versionLocalVersionPath-0").contains(QStringLiteral("/tmp/game/versions/1.19.4")));

    // 官方版本清单：真实 VersionListModel，点击 1.20.2 选中。
    QQuickItem *versionList = fx.item("versionInstallVersionList");
    QVERIFY2(versionList && versionList->isVisible(), "official version list should be visible");
    QQuickItem *v1202 = fx.item("versionInstallVersion-1.20.2");
    QVERIFY2(v1202, "release version 1.20.2 row missing");
    clickItem(fx.win.data(), v1202);
    QTRY_COMPARE(fx.installer.selectedVersionId(), QStringLiteral("1.20.2"));

    // 加载器族/构建：经面板处理函数（ComboBox.onActivated）驱动，下拉框与控制器一致。
    QQuickItem *familyCombo = fx.item("versionInstallLoaderFamilyCombo");
    QQuickItem *buildCombo = fx.item("versionInstallLoaderBuildCombo");
    QVERIFY(familyCombo && buildCombo);
    QCOMPARE(familyCombo->property("count").toInt(), 3);
    call1(panel, "chooseFamily", 2);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    QTRY_COMPARE(familyCombo->property("currentIndex").toInt(), 2);
    QTRY_COMPARE(buildCombo->property("currentIndex").toInt(), 0);
    QCOMPARE(buildCombo->property("count").toInt(), 1);
    QCOMPARE(fx.installer.loaderBuild(), QStringLiteral("47.2.0"));

    // OptiFine：下拉框列出「不安装 + 官方发行版」，官网链接与本地包选择真实绑定。
    QQuickItem *optiFineCombo = fx.item("versionInstallOptiFineCombo");
    QVERIFY(optiFineCombo);
    QCOMPARE(optiFineCombo->property("count").toInt(), 3);
    QCOMPARE(optiFineCombo->property("currentIndex").toInt(), 0);
    call1(panel, "chooseOptiFine", 1);
    QTRY_COMPARE(fx.installer.optiFineBuild(), QStringLiteral("HD_U_I6"));
    QTRY_COMPARE(optiFineCombo->property("currentIndex").toInt(), 1);
    QTRY_VERIFY(fx.installer.optiFineEnabled());
    QTRY_VERIFY(fx.item("versionInstallOptiFinePackageButton")->isEnabled());
    QTRY_VERIFY(fx.item("versionInstallOptiFineSiteUrlLabel")->isVisible());
    QVERIFY(fx.itemText("versionInstallOptiFineSiteUrlLabel").contains(QStringLiteral("optifine.net")));
    QVERIFY(fx.item("versionInstallOptiFineSiteButton") && fx.item("versionInstallOptiFineSiteButton")->isEnabled());
    QTRY_VERIFY(fx.item("versionInstallOptiFineGuidanceLabel")->isVisible());
    QVERIFY(fx.itemText("versionInstallOptiFineGuidanceLabel").contains(QStringLiteral("OptiFine")));
    QVERIFY(fx.itemText("versionInstallOptiFinePackagePathLabel").contains(QStringLiteral("尚未选择")));

    // 本地安装包经 FileDialog.onAccepted → selectOptiFinePackage(本地路径)。
    QObject *packageDialog = fx.object("versionInstallOptiFinePackageDialog");
    QVERIFY2(packageDialog, "OptiFine package FileDialog missing");
    QCOMPARE(packageDialog->property("acceptLabel").toString(), QStringLiteral("打开"));
    QCOMPARE(packageDialog->property("rejectLabel").toString(), QStringLiteral("取消"));
    QCOMPARE(packageDialog->property("fileMode").toInt(), 0); // FileDialog.OpenFile
    QCOMPARE(packageDialog->property("title").toString(), QStringLiteral("选择 OptiFine 本地安装包"));
    QCOMPARE(packageDialog->property("nameFilters").toStringList(),
             (QStringList{QStringLiteral("OptiFine 安装包 (*.jar)"), QStringLiteral("所有文件 (*)")}));
    QTemporaryDir packageDir;
    QVERIFY(packageDir.isValid());
    const QString packagePath = packageDir.path() + "/OptiFine_1.20.1_HD_U_I6.jar";
    { QFile pf(packagePath); QVERIFY(pf.open(QIODevice::WriteOnly)); pf.write("jar"); pf.close(); }
    packageDialog->setProperty("selectedFile", QUrl::fromLocalFile(packagePath));
    QVERIFY2(QMetaObject::invokeMethod(packageDialog, "accepted"), "emitting FileDialog.accepted");
    QTRY_COMPARE(fx.installer.optiFinePackagePath(), packagePath);
    QTRY_VERIFY(fx.itemText("versionInstallOptiFinePackagePathLabel").contains(QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar")));
    QVERIFY(fx.itemText("versionInstallOptiFineStatusLabel").contains(QStringLiteral("已选择本地安装包")));
    QVERIFY(fx.item("versionInstallOptiFineClearButton") && fx.item("versionInstallOptiFineClearButton")->isVisible());

    // 应用：Forge + OptiFine HD U I6 冲突 → 展示原因，不改选择。
    clickObject(fx, "versionInstallApplyButton");
    QCOMPARE(fx.manager.applyCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallErrorBox")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionInstallErrorLabel").contains(QStringLiteral("不兼容")), qPrintable(fx.itemText("versionInstallErrorLabel")));
    QVERIFY2(fx.item("versionAlternativesButton") && fx.item("versionAlternativesButton")->isVisible(), "换成兼容版本 button must appear");
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    QCOMPARE(fx.installer.optiFineBuild(), QStringLiteral("HD_U_I6"));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric")); // 现状未被改动

    // 点击「换成兼容版本」→ 列出有依据备选；确认前不改变选择。
    clickObject(fx, "versionAlternativesButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionAlternativesBox") && fx.item("versionAlternativesBox")->isVisible(), 3000);
    QCOMPARE(fx.manager.offerCount(), 1);
    QCOMPARE(fx.manager.alternatives().size(), 2);
    QVERIFY(fx.item("versionAlternativeRow-0") && fx.item("versionAlternativeRow-1"));
    QVERIFY(fx.item("versionAlternativeRadio-0") && fx.item("versionAlternativeRadio-1"));
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("forge")); // 尚未确认
    clickObject(fx, "versionAlternativeConfirmButton");
    QCOMPARE(fx.manager.chooseCount(), 1);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    QVERIFY2(fx.manager.applyCount() == 1, "confirming alternative must NOT auto-apply");
    QTRY_VERIFY(!fx.item("versionAlternativesBox")->isVisible());
    QVERIFY2(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("安装并应用")), qPrintable(fx.itemText("versionInstallStatusLabel")));
    QVERIFY(fx.item("versionInstallApplyButton")->isEnabled());

    // 显式点击安装并应用 → 生效并刷新主列表。
    clickObject(fx, "versionInstallApplyButton");
    QCOMPARE(fx.manager.applyCount(), 2);
    QTRY_COMPARE(fx.manager.stateValue("minecraft"), QStringLiteral("1.20.2"));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QStringLiteral("HD_U_I6"));
    QTRY_VERIFY(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("已应用")));

    // 返回版本列表：释放安装会话（endInstall），面板销毁，主列表显示新状态。
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QString());
    QTRY_COMPARE(fx.itemText("versionRowVersion-minecraft"), QStringLiteral("1.20.2"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Fabric Loader 0.15.11"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("HD_U_I6"));
    QTRY_COMPARE(fx.itemText("versionGameValue"), QStringLiteral("1.20.2"));
    QTRY_COMPARE(fx.itemText("versionLoaderValue"), QStringLiteral("Fabric Loader 0.15.11"));
    QVERIFY(fx.itemEnabled("versionRollbackButton"));
    fx.assertNoWarnings();
}

// 安装 Mod 加载器 / 管理 OptiFine（保持当前版本与加载器）/ 改用本地版本 / 返回释放会话。
void VersionPaneTests::loaderOptiFineModesAndLocalVersion()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);

    // ---- 管理 OptiFine（默认 Fabric 实例）：只显示摘要 + OptiFine 区；缺本地包时失败并说明原因 ----
    clickObject(fx, "versionManageOptiFineButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QQuickItem *panel = fx.item("versionInstallPanel");
    QTRY_COMPARE(fx.itemText("versionInstallTitle"), QStringLiteral("管理 OptiFine"));
    QVERIFY(fx.item("versionInstallSummary")->isVisible());
    QVERIFY(!fx.item("versionInstallVersionSection")->isVisible());
    QVERIFY(!fx.item("versionInstallLoaderSection")->isVisible());
    QVERIFY(fx.item("versionInstallOptiFineSection")->isVisible());
    QVERIFY(fx.itemText("versionInstallCurrentVersionLabel").contains(QStringLiteral("1.20.1")));
    QVERIFY(fx.itemText("versionInstallCurrentLoaderLabel").contains(QStringLiteral("Fabric Loader")));
    call1(panel, "chooseOptiFine", 1);
    QTRY_COMPARE(fx.installer.optiFineBuild(), QStringLiteral("HD_U_I6"));
    QTRY_VERIFY(fx.installer.optiFineEnabled());
    // 未选本地包直接应用：失败并展示原因，不改变实例。
    clickObject(fx, "versionInstallApplyButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallErrorBox")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionInstallErrorLabel").contains(QStringLiteral("本地安装包")), qPrintable(fx.itemText("versionInstallErrorLabel")));
    QCOMPARE(fx.manager.stateValue("optiFine"), QString());
    // 选择真实存在的本地 .jar 安装包后重新应用成功。
    QTemporaryDir packageDir;
    QVERIFY(packageDir.isValid());
    const QString packagePath = packageDir.path() + "/OptiFine_1.20.1_HD_U_I6.jar";
    { QFile pf(packagePath); QVERIFY(pf.open(QIODevice::WriteOnly)); pf.write("jar"); pf.close(); }
    QObject *packageDialog = fx.object("versionInstallOptiFinePackageDialog");
    QVERIFY(packageDialog);
    packageDialog->setProperty("selectedFile", QUrl::fromLocalFile(packagePath));
    QVERIFY2(QMetaObject::invokeMethod(packageDialog, "accepted"), "emitting FileDialog.accepted");
    QTRY_COMPARE(fx.installer.optiFinePackagePath(), packagePath);
    QTRY_VERIFY(fx.item("versionInstallOptiFineClearButton")->isVisible());
    clickObject(fx, "versionInstallApplyButton");
    QTRY_COMPARE(fx.manager.stateValue("optiFine"), QStringLiteral("HD_U_I6"));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-optifine") != nullptr, 3000);
    QCOMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("HD_U_I6"));
    QCOMPARE(fx.itemText("versionLoaderValue"), QStringLiteral("Fabric Loader 0.15.11"));

    // ---- 安装 Mod 加载器：只显示摘要 + 加载器 + OptiFine 区，不显示版本清单；可同时把 OptiFine 改为不安装 ----
    clickObject(fx, "versionInstallLoaderButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    panel = fx.item("versionInstallPanel");
    QTRY_COMPARE(fx.itemText("versionInstallTitle"), QStringLiteral("安装 Mod 加载器"));
    QVERIFY(fx.item("versionInstallSummary")->isVisible());
    QVERIFY(fx.itemText("versionInstallCurrentVersionLabel").contains(QStringLiteral("1.20.1")));
    QVERIFY(fx.itemText("versionInstallCurrentLoaderLabel").contains(QStringLiteral("Fabric Loader")));
    QVERIFY(fx.itemText("versionInstallCurrentOptiFineLabel").contains(QStringLiteral("HD U I6")));
    QVERIFY(!fx.item("versionInstallVersionSection")->isVisible());
    QVERIFY(fx.item("versionInstallLoaderSection")->isVisible());
    QVERIFY(fx.item("versionInstallOptiFineSection")->isVisible());
    QVERIFY(!fx.item("versionInstallVersionList") || !fx.item("versionInstallVersionList")->isVisible());
    call1(panel, "chooseFamily", 2);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    QTRY_COMPARE(fx.installer.loaderBuild(), QStringLiteral("47.2.0"));
    // Forge + OptiFine HD U I6 不兼容：把 OptiFine 选为「不安装」，避免冲突后再应用。
    call1(panel, "chooseOptiFine", 0);
    QTRY_VERIFY(!fx.installer.optiFineEnabled());
    clickObject(fx, "versionInstallApplyButton");
    QTRY_COMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("forge"));
    QCOMPARE(fx.manager.stateValue("loaderVersion"), QStringLiteral("47.2.0"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QString());
    QTRY_VERIFY(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("已应用")));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 2);
    QTRY_COMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Forge 47.2.0"));
    QCOMPARE(fx.itemText("versionRowName-loader"), QStringLiteral("模组加载器"));
    QCOMPARE(fx.itemText("versionLoaderValue"), QStringLiteral("Forge 47.2.0"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("未安装"));
    QVERIFY(!fx.item("versionRowToggle-optifine")->isEnabled());

    // ---- 改用本地已有版本：先释放安装会话，再 action localVersion；关闭面板并回滚可用 ----
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QVERIFY(fx.item("versionLocalVersionsBox") && fx.item("versionLocalVersionsBox")->isVisible());
    QVERIFY(fx.item("versionLocalUseButton-0") && fx.item("versionLocalUseButton-0")->isEnabled());
    clickObject(fx, "versionLocalUseButton-0");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QTRY_COMPARE(fx.manager.lastAction().op, QStringLiteral("localVersion"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("minecraft"));
    QCOMPARE(fx.manager.lastAction().value, QStringLiteral("/tmp/game/versions/1.19.4"));
    QCOMPARE(fx.manager.endInstallCount(), 3);
    QCOMPARE(fx.manager.activeId(), QString());
    QTRY_COMPARE(fx.manager.stateValue("minecraft"), QStringLiteral("1.19.4"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-minecraft"), QStringLiteral("1.19.4"));
    QTRY_VERIFY(fx.itemText("versionStatusLabel").contains(QStringLiteral("已改用本地版本")));
    QTRY_VERIFY(fx.itemEnabled("versionRollbackButton"));

    // ---- 打开后直接返回：释放会话，不产生任何改动 ----
    const int beforeApply = fx.manager.applyCount();
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 4);
    QCOMPARE(fx.manager.activeId(), QString());
    QCOMPARE(fx.manager.applyCount(), beforeApply);
    fx.assertNoWarnings();
}

// 冲突且无法证明兼容：禁止应用并保留现状；调整选择后解除拦截，仍须显式应用。
void VersionPaneTests::conflictWithoutAlternatives()
{
    VersionPaneFixture fx(true);
    fx.manager.setLoader(QStringLiteral("forge"), QStringLiteral("47.2.0"));
    fx.manager.setOptiFine(QStringLiteral("HD_U_I6"));
    fx.manager.setNoAlternatives(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-optifine") != nullptr, 5000);
    QCOMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("HD_U_I6"));

    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QQuickItem *panel = fx.item("versionInstallPanel");
    // 实例已有 OptiFine：开始会话即带入当前选择；先选择本地包以只验证冲突路径。
    QTRY_VERIFY(fx.installer.optiFineEnabled());
    QVERIFY(fx.installer.selectOptiFinePackage(QStringLiteral("/tmp/game/OptiFine_1.20.1_HD_U_I6.jar")));
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));

    clickObject(fx, "versionInstallApplyButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallErrorBox")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionInstallErrorLabel").contains(QStringLiteral("不兼容")), qPrintable(fx.itemText("versionInstallErrorLabel")));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("forge"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QStringLiteral("HD_U_I6"));

    // 无法证明兼容：给出说明、禁止应用、保留现状。
    clickObject(fx, "versionAlternativesButton");
    QCOMPARE(fx.manager.offerCount(), 1);
    QTRY_VERIFY(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("无法证明")));
    QVERIFY2(!fx.item("versionInstallApplyButton")->isEnabled(), "apply must be blocked when no compatible alternative can be proven");
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    QCOMPARE(fx.installer.optiFineBuild(), QStringLiteral("HD_U_I6"));
    QCOMPARE(fx.manager.chooseCount(), 0);
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("forge"));
    QVERIFY(!fx.item("versionAlternativesBox")->isVisible());

    // 玩家自行调整选择（换成 Fabric Loader）→ 拦截解除，仍须点击安装并应用。
    call1(panel, "chooseFamily", 1);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    QTRY_VERIFY(fx.item("versionInstallApplyButton")->isEnabled());
    QVERIFY2(fx.itemText("versionInstallStatusLabel").indexOf(QStringLiteral("无法证明")) < 0,
             qPrintable(fx.itemText("versionInstallStatusLabel")));
    const int beforeApply = fx.manager.applyCount();
    clickObject(fx, "versionInstallApplyButton");
    QCOMPARE(fx.manager.applyCount(), beforeApply + 1);
    QTRY_COMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QStringLiteral("HD_U_I6"));
    QCOMPARE(fx.manager.chooseCount(), 0);
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QTRY_COMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Fabric Loader 0.15.11"));
    fx.assertNoWarnings();
}

// 异步应用：忙碌时禁用应用并显示取消；取消保留现状；完成后提示已应用并可返回。
void VersionPaneTests::asyncApplyAndCancel()
{
    VersionPaneFixture fx(true);
    fx.manager.setAsyncApply(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);

    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    clickObject(fx, "versionInstallApplyButton");
    QTRY_VERIFY(fx.manager.busy());
    QTRY_VERIFY(!fx.item("versionInstallApplyButton")->isEnabled());
    QCOMPARE(fx.itemText("versionInstallApplyButton"), QStringLiteral("正在应用…"));
    QVERIFY(fx.item("versionInstallCancelButton") && fx.item("versionInstallCancelButton")->isVisible());
    QTRY_VERIFY(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("正在应用")));

    // 取消：调用 manager.cancel()，不改变实例，仍留在面板中。
    clickObject(fx, "versionInstallCancelButton");
    QCOMPARE(fx.manager.cancelCount(), 1);
    QTRY_VERIFY(!fx.manager.busy());
    QTRY_VERIFY(!fx.item("versionInstallCancelButton")->isVisible());
    QTRY_VERIFY(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("取消")));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    QVERIFY(fx.item("versionInstallApplyButton")->isEnabled());
    QVERIFY(fx.item("versionInstallPanel") != nullptr);

    // 再次应用并完成：提示已应用，可返回；返回后会话释放、主列表刷新。
    clickObject(fx, "versionInstallApplyButton");
    QTRY_VERIFY(fx.manager.busy());
    QCOMPARE(fx.manager.applyCount(), 2);
    fx.manager.completeAsyncApply();
    QTRY_VERIFY(!fx.manager.busy());
    QTRY_VERIFY(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("已应用")));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QString());
    QVERIFY(fx.item("versionStatusLabel") && fx.itemText("versionStatusLabel").contains(QStringLiteral("已应用")));
    fx.assertNoWarnings();
}

// activeId 只绑定发起实例：别的实例持有会话时不显示它的错误；发起面板失败时说明原因且不打开面板。
void VersionPaneTests::foreignSessionGuard()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);

    fx.manager.setForeignSession(QStringLiteral("other-inst"));
    QTest::qWait(80);
    QVERIFY2(!fx.item("versionStatusLabel")->isVisible(), "foreign instance error must not leak into this pane");
    QVERIFY(!fx.itemText("versionActionHintLabel").contains(QStringLiteral("另一个实例")));

    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionStatusLabel")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionStatusLabel").contains(QStringLiteral("另一个实例")), qPrintable(fx.itemText("versionStatusLabel")));
    QVERIFY2(fx.item("versionInstallPanel") == nullptr, "install panel must not open when beginInstall fails");
    QCOMPARE(fx.manager.activeId(), QStringLiteral("other-inst"));

    // 会话释放后可正常打开；打开后返回释放。
    fx.manager.clearForeignSession();
    QTest::qWait(60);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QString());
    fx.assertNoWarnings();
}

// 行操作冲突（如启用与 OptiFine 不兼容的加载器）：说明原因 → 换成兼容版本 → 确认只调整安装选择/会话，
// 仍需在安装面板显式点击「安装并应用」；面板不得重复 beginInstall 重置预选。
void VersionPaneTests::actionConflictOffersCompatibleAlternative()
{
    VersionPaneFixture fx(true);
    fx.manager.setLoader(QStringLiteral("fabric"), QStringLiteral("0.15.11"));
    fx.manager.setOptiFine(QStringLiteral("HD_U_I6"));
    fx.manager.setActionConflict(true, true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-optifine") != nullptr, 5000);
    QCOMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("HD_U_I6"));
    QVERIFY(fx.item("versionRowToggle-loader")->isEnabled());

    // 行操作冲突：切换加载器失败，说明原因并保留现状。
    clickItem(fx.win.data(), fx.item("versionRowToggle-loader"));
    QCOMPARE(fx.manager.lastAction().op, QStringLiteral("toggle"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("loader"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionConflictBox") && fx.item("versionConflictBox")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionConflictReasonLabel").contains(QStringLiteral("兼容依据")), qPrintable(fx.itemText("versionConflictReasonLabel")));
    QVERIFY2(fx.item("versionPaneAlternativesButton") && fx.item("versionPaneAlternativesButton")->isVisible(), "换成兼容版本 button must be visible");
    QVERIFY2(fx.itemText("versionStatusLabel").contains(QStringLiteral("存在冲突")), qPrintable(fx.itemText("versionStatusLabel")));
    QCOMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Fabric Loader 0.15.11"));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QStringLiteral("HD_U_I6"));
    QCOMPARE(fx.manager.beginCount(), 0);
    QVERIFY(fx.item("versionRowToggle-loader")->property("checked").toBool());

    // 点「换成兼容版本」→ 列出候选；确认前不改任何选择、不打开安装会话。
    clickObject(fx, "versionPaneAlternativesButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionPaneAlternativesBox") && fx.item("versionPaneAlternativesBox")->isVisible(), 3000);
    QCOMPARE(fx.manager.offerCount(), 1);
    QCOMPARE(fx.manager.alternatives().size(), 2);
    QVERIFY(fx.item("versionPaneAlternativeRow-0") && fx.item("versionPaneAlternativeRow-1"));
    QVERIFY(fx.item("versionPaneAlternativeRadio-0") && fx.item("versionPaneAlternativeRadio-1"));
    QCOMPARE(fx.manager.chooseCount(), 0);
    QCOMPARE(fx.manager.beginCount(), 0);
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("none")); // 尚未调整

    // 确认换成兼容版本：控制器为备选打开安装会话并调整安装选择；实例尚未写入。
    clickObject(fx, "versionPaneAlternativeConfirmButton");
    QCOMPARE(fx.manager.chooseCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.beginCount(), 1); // 面板不得再次 beginInstall（会重置预选）
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric")); // 未应用
    QCOMPARE(fx.manager.applyCount(), 0);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    QTRY_VERIFY(!fx.installer.optiFineEnabled());
    QTRY_VERIFY2(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("兼容候选")), qPrintable(fx.itemText("versionInstallStatusLabel")));
    QVERIFY(fx.item("versionInstallApplyButton")->isEnabled());

    // 显式点击安装并应用 → 写入实例；返回释放会话。
    clickObject(fx, "versionInstallApplyButton");
    QCOMPARE(fx.manager.applyCount(), 1);
    QTRY_COMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("forge"));
    QCOMPARE(fx.manager.stateValue("loaderVersion"), QStringLiteral("47.2.0"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QString());
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QString());
    QTRY_COMPARE(fx.itemText("versionRowVersion-loader"), QStringLiteral("Forge 47.2.0"));
    QTRY_COMPARE(fx.itemText("versionRowVersion-optifine"), QStringLiteral("未安装"));
    QCOMPARE(fx.itemText("versionLoaderValue"), QStringLiteral("Forge 47.2.0"));
    fx.assertNoWarnings();
}

// 冲突但无法证明兼容：不提供候选、禁止改动、保留现状并说明原因。
void VersionPaneTests::actionConflictUnprovableKeepsState()
{
    VersionPaneFixture fx(true);
    fx.manager.setLoader(QStringLiteral("fabric"), QStringLiteral("0.15.11"));
    fx.manager.setOptiFine(QStringLiteral("HD_U_I6"));
    fx.manager.setActionConflict(true, false);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-optifine") != nullptr, 5000);
    clickItem(fx.win.data(), fx.item("versionRowToggle-loader"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionStatusLabel")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionStatusLabel").contains(QStringLiteral("没有可证明兼容的备选")), qPrintable(fx.itemText("versionStatusLabel")));
    QVERIFY2(!fx.item("versionConflictBox")->isVisible(), "conflict box should not show without candidates");
    QVERIFY2(!fx.item("versionPaneAlternativesButton")->isVisible(), "换成兼容版本 must be hidden without candidates");
    QCOMPARE(fx.manager.stateValue("loaderFamily"), QStringLiteral("fabric"));
    QCOMPARE(fx.manager.stateValue("optiFine"), QStringLiteral("HD_U_I6"));
    QVERIFY(fx.item("versionRowToggle-loader")->property("checked").toBool());
    QVERIFY(fx.item("versionRowToggle-loader")->isEnabled());
    QCOMPARE(fx.manager.beginCount(), 0);
    QCOMPARE(fx.manager.chooseCount(), 0);
    QCOMPARE(fx.manager.applyCount(), 0);
    fx.assertNoWarnings();
}

// 未打开安装面板的行操作冲突按稳定实例 id 归属：B 的面板不展示/不采用/不清除 A 的候选与冲突说明，
// B 自己的错误不挤进 A 的候选；切回 A 后候选仍可用，过期/归属不符的候选不得被套用。
void VersionPaneTests::conflictOwnerIsolationAcrossPanes()
{
    VersionPaneFixture fx(true);
    fx.manager.setLoader(QStringLiteral("fabric"), QStringLiteral("0.15.11"));
    fx.manager.setOptiFine(QStringLiteral("HD_U_I6"));
    fx.manager.setActionConflict(true, true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-optifine") != nullptr, 5000);

    // A 触发行操作冲突（未打开安装面板）：冲突与候选归属 A。
    clickItem(fx.win.data(), fx.item("versionRowToggle-loader"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionConflictBox") && fx.item("versionConflictBox")->isVisible(), 3000);
    const QString reasonA = fx.itemText("versionConflictReasonLabel");
    QVERIFY2(reasonA.contains(QStringLiteral("兼容依据")), qPrintable(reasonA));
    QCOMPARE(fx.manager.alternativesOwnerId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.conflictOwnerId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.alternatives().size(), 2);

    // 面板切到 B：A 的候选与冲突说明不得出现（归属不符/候选过期时隐藏）。
    fx.win->setProperty("instanceId", QStringLiteral("inst-b"));
    QTRY_VERIFY_WITH_TIMEOUT(!fx.item("versionConflictBox") || !fx.item("versionConflictBox")->isVisible(), 3000);
    QVERIFY2(!fx.item("versionPaneAlternativeRow-0"), "foreign candidates must not be rendered");
    // B 自己的错误消息归属 B：显示在 B 的状态区，但不得替换 A 的候选说明或清除 A 的冲突。
    QVERIFY(!fx.manager.action(QStringLiteral("inst-b"), QStringLiteral("toggle"), QStringLiteral("loader"), QString()));
    QCOMPARE(fx.manager.errorOwnerId(), QStringLiteral("inst-b"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionStatusLabel").contains(QStringLiteral("实例不存在")), 3000);
    const QString reasonLabelB = fx.item("versionConflictReasonLabel") ? fx.itemText("versionConflictReasonLabel") : QString();
    QVERIFY2(!reasonLabelB.contains(QStringLiteral("兼容依据")), "A conflict reason must not leak into B");
    QCOMPARE(fx.manager.alternativesOwnerId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.conflictOwnerId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.alternatives().size(), 2);
    QVERIFY2(fx.manager.conflictReason().contains(QStringLiteral("兼容依据")), qPrintable(fx.manager.conflictReason()));

    // B 不能套用 A 的候选：索引再合法也被拒绝，安装器选择保持不变。
    bool chosen = true;
    QVERIFY(QMetaObject::invokeMethod(&fx.manager, "chooseAlternative", Qt::DirectConnection,
                                      Q_RETURN_ARG(bool, chosen), Q_ARG(QString, QStringLiteral("inst-b")), Q_ARG(int, 0)));
    QVERIFY(!chosen);
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("none"));
    QCOMPARE(fx.manager.alternatives().size(), 2);
    QCOMPARE(fx.manager.alternativesOwnerId(), QStringLiteral("inst-a"));

    // 切回 A：A 的冲突与候选仍在，显示的是 A 自己的原因（不是 B 的错误），候选仍可采用。
    fx.win->setProperty("instanceId", QStringLiteral("inst-a"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionConflictBox") && fx.item("versionConflictBox")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionConflictReasonLabel").contains(QStringLiteral("兼容依据")), qPrintable(fx.itemText("versionConflictReasonLabel")));
    QVERIFY2(!fx.itemText("versionConflictReasonLabel").contains(QStringLiteral("实例不存在")), "B error must not replace A conflict reason");
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionStatusLabel").contains(QStringLiteral("存在冲突")), 3000);
    QVERIFY(fx.item("versionPaneAlternativesButton")->isVisible());
    clickObject(fx, "versionPaneAlternativesButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionPaneAlternativesBox") && fx.item("versionPaneAlternativesBox")->isVisible(), 3000);
    clickObject(fx, "versionPaneAlternativeConfirmButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    QVERIFY(!fx.installer.optiFineEnabled());
    fx.assertNoWarnings();
}
// 目标实例运行/准备启动：修改按钮与复选框禁用并显示原因；目录查看、搜索、刷新与只读重新加载仍可用；
// 操作层直接调用也不写入；另一个实例运行不影响本实例的可写判断。
void VersionPaneTests::runningAndPreparingDisableVersionModification()
{
    VersionPaneFixture fx(true);
    fx.manager.setHasRollback(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-loader") != nullptr, 5000);

    // 基线（未运行）：可写操作与复选框可用。
    QVERIFY(fx.item("versionRowToggle-loader")->isEnabled());
    QVERIFY(fx.item("versionChangeButton")->isEnabled());
    QVERIFY(fx.item("versionInstallLoaderButton")->isEnabled());
    QVERIFY(fx.item("versionManageOptiFineButton")->isEnabled());
    QVERIFY(fx.item("versionAddToJarButton")->isEnabled());
    QVERIFY(fx.item("versionReplaceJarButton")->isEnabled());
    QVERIFY(fx.item("versionDownloadAllButton")->isEnabled());
    QVERIFY(fx.item("versionRollbackButton")->isEnabled());
    QVERIFY(fx.item("versionLwjglCombo") && fx.item("versionLwjglCombo")->isEnabled());
    // 选中末尾补丁行：上移/删除在未运行时可用，便于验证运行态确实由启动状态禁用。
    clickName(fx, "versionRow-patch:1");
    QTRY_COMPARE(pane->property("selectedKey").toString(), QStringLiteral("patch:1"));
    QVERIFY(fx.item("versionMoveUpButton")->isEnabled());
    QVERIFY(fx.item("versionDeleteButton")->isEnabled());

    // 准备启动（runningInstanceId 指向本实例）：禁用并显示「启动准备」原因。
    fx.instances.setRunningInstanceId(QStringLiteral("inst-a"));
    fx.instances.setLaunchState(QStringLiteral("preparing"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionActionHintLabel").contains(QStringLiteral("启动准备")), 3000);
    QVERIFY2(!fx.item("versionRowToggle-loader")->isEnabled(), "checkbox must be disabled while preparing");
    const QStringList modifyButtons = {
        QStringLiteral("versionChangeButton"), QStringLiteral("versionMoveUpButton"),
        QStringLiteral("versionMoveDownButton"), QStringLiteral("versionDeleteButton"),
        QStringLiteral("versionRollbackButton"), QStringLiteral("versionInstallLoaderButton"),
        QStringLiteral("versionManageOptiFineButton"), QStringLiteral("versionAddToJarButton"),
        QStringLiteral("versionReplaceJarButton"), QStringLiteral("versionDownloadAllButton")
    };
    for (const QString &name : modifyButtons) {
        QVERIFY2(fx.item(name) && !fx.item(name)->isEnabled(), qPrintable(QStringLiteral("must be disabled while preparing: ") + name));
    }
    QVERIFY2(!fx.item("versionLwjglCombo")->isEnabled(), "LWJGL combo must be disabled while preparing");

    // 目录查看、搜索、刷新与只读重新加载保持可用。
    QVERIFY(fx.item("instanceVersionRefreshButton")->isEnabled());
    QVERIFY(fx.item("versionSearchField")->isEnabled());
    QVERIFY(fx.item("versionOpenGameButton")->isEnabled());
    QVERIFY(fx.item("versionOpenLibrariesButton")->isEnabled());
    QVERIFY(fx.item("versionReloadButton")->isEnabled());
    QVERIFY(fx.item("instanceOpenVersionDirButton")->isEnabled());
    QVERIFY(fx.item("instanceOpenInstanceDirButton")->isEnabled());

    // 操作层兜底：绕过禁用控件直接调用也不写入、不打开安装会话。
    const int actionsBefore = fx.manager.actions().size();
    QCOMPARE(call1(pane, "toggleRow", QStringLiteral("loader")).toBool(), false);
    QCOMPARE(call1(pane, "chooseLwjgl", QStringLiteral("3.4.3")).toBool(), false);
    QCOMPARE(call1(pane, "beginInstall", QStringLiteral("change")).toBool(), false);
    QCOMPARE(fx.manager.actions().size(), actionsBefore);
    QCOMPARE(fx.manager.beginCount(), 0);
    QVERIFY2(fx.item("versionInstallPanel") == nullptr, "install panel must not open while preparing");
    QVERIFY2(pane->property("errorText").toString().contains(QStringLiteral("启动准备")), qPrintable(pane->property("errorText").toString()));

    // 搜索与只读操作真实生效。
    fx.item("versionSearchField")->setProperty("text", QStringLiteral("loader"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionSearchCountLabel") == QStringLiteral("1/7"), 3000);
    QVERIFY(fx.item("versionRow-loader") != nullptr);
    fx.item("versionSearchField")->setProperty("text", QString());
    QTRY_VERIFY_WITH_TIMEOUT(!fx.item("versionSearchCountLabel")->isVisible(), 3000);
    QTRY_COMPARE(fx.item("versionComponentList")->property("count").toInt(), 7);
    clickItem(fx.win.data(), fx.item("instanceVersionRefreshButton"));
    QCOMPARE(fx.manager.actions().size(), actionsBefore);
    clickObject(fx, "versionReloadButton");
    QTRY_COMPARE(fx.manager.reloadCount(), 1);
    clickObject(fx, "versionOpenGameButton");
    QTRY_COMPARE(fx.manager.openGameCount(), 1);
    QCOMPARE(fx.manager.actions().size(), actionsBefore + 2);
    clickObject(fx, "instanceOpenVersionDirButton");
    clickObject(fx, "instanceOpenInstanceDirButton");
    QCOMPARE(fx.files.versionOpenCount(), 1);
    QCOMPARE(fx.files.folderOpenCount(), 1);
    QVERIFY(fx.itemText("versionActionHintLabel").contains(QStringLiteral("启动准备")));

    // 运行中同样禁用并显示原因。
    fx.instances.setLaunchState(QStringLiteral("running"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionActionHintLabel").contains(QStringLiteral("运行中")), 3000);
    QVERIFY(!fx.item("versionRowToggle-loader")->isEnabled());
    QVERIFY(!fx.item("versionChangeButton")->isEnabled());
    QVERIFY(fx.item("versionReloadButton")->isEnabled());
    QVERIFY(fx.item("versionOpenGameButton")->isEnabled());
    QCOMPARE(call1(pane, "toggleRow", QStringLiteral("loader")).toBool(), false);
    QCOMPARE(fx.manager.actions().size(), actionsBefore + 2);

    // 另一个实例运行：不影响本实例的可写判断（后端守卫另行决定是否拒绝）。
    fx.instances.setRunningInstanceId(QStringLiteral("inst-b"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRowToggle-loader")->isEnabled(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionChangeButton")->isEnabled(), 3000);
    QVERIFY(!fx.itemText("versionActionHintLabel").contains(QStringLiteral("运行中")));
    QVERIFY(fx.itemText("versionActionHintLabel").contains(QStringLiteral("已选择")));

    // 运行结束：恢复可写，真实点击复选框生效。
    fx.instances.clearRunning();
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRowToggle-loader")->isEnabled(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionMoveUpButton")->isEnabled(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionChangeButton")->isEnabled(), 3000);
    clickItem(fx.win.data(), fx.item("versionRowToggle-loader"));
    QTRY_COMPARE(fx.manager.lastAction().op, QStringLiteral("toggle"));
    QCOMPARE(fx.manager.lastAction().key, QStringLiteral("loader"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionRowVersion-loader").contains(QStringLiteral("已禁用")), 3000);
    fx.assertNoWarnings();
}

// 面板打开期间目标实例开始准备/运行：禁用修改与共享安装器选择、显示原因；搜索/返回可用；
// 操作层直接调用不会写入实例、不会改动安装器、不会取消任务；运行结束后恢复并可正常应用。
void VersionPaneTests::runningTargetBlocksInstallPanelModification()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QQuickItem *panel = fx.item("versionInstallPanel");
    QVERIFY(panel);
    QVERIFY(fx.item("versionInstallApplyButton") && fx.item("versionInstallApplyButton")->isEnabled());
    QVERIFY(!fx.item("versionInstallBlockReasonLabel")->isVisible());
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    QCOMPARE(fx.installer.selectedVersionId(), QStringLiteral("1.20.1"));

    // 准备启动。
    fx.instances.setRunningInstanceId(QStringLiteral("inst-a"));
    fx.instances.setLaunchState(QStringLiteral("preparing"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallBlockReasonLabel")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionInstallBlockReasonLabel").contains(QStringLiteral("启动准备")),
             qPrintable(fx.itemText("versionInstallBlockReasonLabel")));
    QVERIFY2(!fx.item("versionInstallApplyButton")->isEnabled(), "apply must be disabled while preparing");
    QVERIFY(!fx.item("versionInstallLoaderFamilyCombo")->isEnabled());
    QVERIFY(!fx.item("versionInstallLoaderBuildCombo")->isEnabled());
    QVERIFY(!fx.item("versionInstallOptiFineCombo")->isEnabled());
    QVERIFY(!fx.item("versionLocalUseButton-0")->isEnabled());
    QVERIFY(fx.item("versionInstallSearchField")->isEnabled());
    QVERIFY(fx.item("versionInstallBackButton")->isEnabled());

    // 操作层兜底：直接调用也不写实例、不改共享安装器、不切换本地版本、不取消。
    QCOMPARE(fx.manager.applyCount(), 0);
    QCOMPARE(call0(panel, "applyInstall").toBool(), false);
    QCOMPARE(fx.manager.applyCount(), 0);
    call1(panel, "chooseVersion", QStringLiteral("1.20.2"));
    QCOMPARE(fx.installer.selectedVersionId(), QStringLiteral("1.20.1"));
    call1(panel, "chooseFamily", 2);
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    call1(panel, "chooseOptiFine", 1);
    QVERIFY(!fx.installer.optiFineEnabled());
    call1(panel, "requestLocalVersion", QStringLiteral("/tmp/game/versions/1.19.4"));
    QCOMPARE(fx.manager.actions().size(), 0);
    QVERIFY2(fx.item("versionInstallPanel") != nullptr, "blocked local version switch must keep the panel open");
    call0(panel, "cancelOperation");
    QCOMPARE(fx.manager.cancelCount(), 0);
    QCOMPARE(fx.manager.stateValue("minecraft"), QStringLiteral("1.20.1"));

    // 运行中同样禁用并显示原因。
    fx.instances.setLaunchState(QStringLiteral("running"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.itemText("versionInstallBlockReasonLabel").contains(QStringLiteral("运行中")), 3000);
    QVERIFY(!fx.item("versionInstallApplyButton")->isEnabled());
    QVERIFY(!fx.item("versionInstallLoaderFamilyCombo")->isEnabled());

    // 结束运行：解除禁用，真实点击「安装并应用」生效；返回释放会话。
    fx.instances.clearRunning();
    QTRY_VERIFY_WITH_TIMEOUT(!fx.item("versionInstallBlockReasonLabel")->isVisible(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallApplyButton")->isEnabled(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallLoaderFamilyCombo")->isEnabled(), 3000);
    clickObject(fx, "versionInstallApplyButton");
    QTRY_COMPARE(fx.manager.applyCount(), 1);
    QCOMPARE(fx.manager.stateValue("minecraft"), QStringLiteral("1.20.1"));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallAttempts(), 1);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QString());
    fx.assertNoWarnings();
}


// 面板打开期间另一个实例持有会话：不采用其错误/状态，禁用修改与共享安装器选择，取消按钮不显示，
// 操作层也不会取消/释放/修改对方任务；返回只关闭本面板，不释放对方会话。
void VersionPaneTests::foreignSessionInPanelBlocksCancelAndRelease()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QQuickItem *panel = fx.item("versionInstallPanel");
    QVERIFY(panel);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QVERIFY(fx.item("versionInstallApplyButton")->isEnabled());

    // 外来会话（空闲）：显示原因、禁用控件；操作层不写实例/不改共享安装器/不切本地版本。
    fx.manager.setForeignSession(QStringLiteral("other-inst"));
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallBlockReasonLabel")->isVisible(), 3000);
    QVERIFY2(fx.itemText("versionInstallBlockReasonLabel").contains(QStringLiteral("另一个实例")),
             qPrintable(fx.itemText("versionInstallBlockReasonLabel")));
    QVERIFY2(!fx.item("versionInstallApplyButton")->isEnabled(), "apply must be disabled while another instance holds the session");
    QVERIFY(!fx.item("versionInstallLoaderFamilyCombo")->isEnabled());
    QVERIFY(!fx.item("versionInstallLoaderBuildCombo")->isEnabled());
    QVERIFY(!fx.item("versionInstallOptiFineCombo")->isEnabled());
    QVERIFY(!fx.item("versionLocalUseButton-0")->isEnabled());
    QVERIFY(fx.item("versionInstallSearchField")->isEnabled());
    QVERIFY(fx.item("versionInstallBackButton")->isEnabled());
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    QCOMPARE(fx.installer.selectedVersionId(), QStringLiteral("1.20.1"));

    QCOMPARE(fx.manager.applyCount(), 0);
    QCOMPARE(call0(panel, "applyInstall").toBool(), false);
    QCOMPARE(fx.manager.applyCount(), 0);
    call1(panel, "chooseVersion", QStringLiteral("1.20.2"));
    QCOMPARE(fx.installer.selectedVersionId(), QStringLiteral("1.20.1"));
    call1(panel, "chooseFamily", 2);
    QCOMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    call1(panel, "chooseOptiFine", 1);
    QVERIFY(!fx.installer.optiFineEnabled());
    call1(panel, "requestLocalVersion", QStringLiteral("/tmp/game/versions/1.19.4"));
    QCOMPARE(fx.manager.actions().size(), 0);
    QVERIFY2(fx.item("versionInstallPanel") != nullptr, "blocked local version switch must keep the panel open");
    QCOMPARE(fx.manager.endInstallAttempts(), 0);
    QCOMPARE(fx.manager.endInstallCount(), 0);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("other-inst"));

    // 外来会话在途（全局 busy 为真但不属于本实例）：不显示/不执行取消，绝不误取消对方任务。
    fx.manager.setForeignSession(QStringLiteral("other-inst"), true);
    QTRY_VERIFY_WITH_TIMEOUT(fx.manager.busy(), 3000);
    QVERIFY(fx.item("versionInstallBlockReasonLabel")->isVisible());
    QVERIFY2(!fx.item("versionInstallCancelButton")->isVisible(), "foreign busy must not show cancel");
    QVERIFY(!fx.item("versionInstallApplyButton")->isEnabled());
    QVERIFY(fx.item("versionInstallSearchField")->isEnabled());
    call0(panel, "cancelOperation");
    QCOMPARE(fx.manager.cancelCount(), 0);
    QVERIFY2(fx.itemText("versionInstallStatusLabel").contains(QStringLiteral("不会")),
             qPrintable(fx.itemText("versionInstallStatusLabel")));
    QCOMPARE(call0(panel, "applyInstall").toBool(), false);
    QCOMPARE(fx.manager.applyCount(), 0);
    QCOMPARE(fx.manager.endInstallAttempts(), 0);
    QCOMPARE(fx.manager.endInstallCount(), 0);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("other-inst"));

    // 返回只关闭本实例面板：不释放对方会话，不改动对方 activeId。
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallAttempts(), 0);
    QCOMPARE(fx.manager.endInstallCount(), 0);
    QCOMPARE(fx.manager.cancelCount(), 0);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("other-inst"));

    // 对方会话结束后：本实例可重新打开面板，返回时释放自己的会话。
    fx.manager.clearForeignSession();
    QTRY_VERIFY_WITH_TIMEOUT(!fx.manager.busy(), 3000);
    QCOMPARE(fx.manager.activeId(), QString());
    QTest::qWait(60);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallAttempts(), 1);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QString());
    fx.assertNoWarnings();
}

// 离开版本页（分区销毁，模拟切换栏）：释放本实例自己打开的会话；随后另一个实例能正常打开面板。
void VersionPaneTests::leavingVersionPaneReleasesSessionAndAllowsNextInstance()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.endInstallAttempts(), 0);

    // 切换栏：Loader 销毁版本分区（真实 Component.onDestruction）。
    fx.win->setProperty("paneLoaded", false);
    QTRY_VERIFY_WITH_TIMEOUT(fx.pane() == nullptr, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QTRY_COMPARE(fx.manager.endInstallAttempts(), 1);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.cancelCount(), 0);
    QCOMPARE(fx.manager.activeId(), QString());
    QCOMPARE(fx.manager.actions().size(), 0);
    QCOMPARE(fx.manager.applyCount(), 0);

    // 另一个实例重新加载版本分区并打开安装会话：不应被旧会话锁住。
    fx.win->setProperty("instanceId", QStringLiteral("inst-b"));
    fx.win->setProperty("paneLoaded", true);
    QTRY_VERIFY_WITH_TIMEOUT(fx.pane() != nullptr, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionChangeButton") != nullptr, 3000);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-b"));
    QCOMPARE(fx.manager.endInstallAttempts(), 1);
    QVERIFY2(!fx.itemText("versionStatusLabel").contains(QStringLiteral("另一个实例")),
             qPrintable(fx.itemText("versionStatusLabel")));

    // 再次切换栏：只释放 inst-b 自己的会话。
    fx.win->setProperty("paneLoaded", false);
    QTRY_VERIFY_WITH_TIMEOUT(fx.pane() == nullptr, 3000);
    QTRY_COMPARE(fx.manager.endInstallAttempts(), 2);
    QCOMPARE(fx.manager.endInstallCount(), 2);
    QCOMPARE(fx.manager.activeId(), QString());
    fx.assertNoWarnings();
}

// 关闭实例管理窗口（销毁窗口/分区）：释放自己打开的会话；之后另一个实例可正常打开。
void VersionPaneTests::closingInstanceWindowReleasesOwnSession()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QVERIFY(fx.pane());
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.endInstallAttempts(), 0);

    // 与 Main.onInstanceWindowClosing 相同：窗口关闭后销毁 QML 对象。
    QQuickWindow *win = fx.win.data();
    QVERIFY(win);
    win->close();
    win->deleteLater();
    QTRY_VERIFY_WITH_TIMEOUT(fx.win.isNull(), 3000);
    QTRY_COMPARE(fx.manager.endInstallAttempts(), 1);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.cancelCount(), 0);
    QCOMPARE(fx.manager.activeId(), QString());
    QCOMPARE(fx.manager.actions().size(), 0);

    // 旧窗口销毁后，第二实例打开安装会话成功（不再被残留 activeId 锁住）。
    QVERIFY2(fx.manager.beginInstall(QStringLiteral("inst-b")), "second instance must be able to open a session");
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-b"));
    QCOMPARE(fx.manager.endInstallAttempts(), 1);
    fx.manager.endInstall(QStringLiteral("inst-b"));
    QCOMPARE(fx.manager.endInstallAttempts(), 2);
    QCOMPARE(fx.manager.activeId(), QString());
    fx.assertNoWarnings();
}

// 只释放自己确实打开的会话：manager 里已有本实例 activeId（由外部打开）但本分区从未 beginInstall，
// 或 activeId 已变成别的实例时，分区销毁都不得调用 endInstall。
void VersionPaneTests::destroyingPaneNeverReleasesForeignSession()
{
    VersionPaneFixture fx(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);

    // 外部为 inst-a 打开会话（不是本分区打开的）：销毁分区不应释放它。
    QVERIFY(fx.manager.beginInstall(QStringLiteral("inst-a")));
    const int beginBefore = fx.manager.beginCount();
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    fx.win->setProperty("paneLoaded", false);
    QTRY_VERIFY_WITH_TIMEOUT(fx.pane() == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallAttempts(), 0);
    QCOMPARE(fx.manager.endInstallCount(), 0);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.beginCount(), beginBefore);
    fx.manager.endInstall(QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.endInstallAttempts(), 1);
    QCOMPARE(fx.manager.activeId(), QString());

    // 本分区打开会话后 activeId 被另一个实例接管（异常/竞争）：销毁时仍不得释放对方会话。
    fx.win->setProperty("paneLoaded", true);
    QTRY_VERIFY_WITH_TIMEOUT(fx.pane() != nullptr, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionChangeButton") != nullptr, 3000);
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("inst-a"));
    const int beginAfterOpen = fx.manager.beginCount();
    fx.manager.setForeignSession(QStringLiteral("other-inst"));
    QTRY_COMPARE(fx.manager.activeId(), QStringLiteral("other-inst"));
    fx.win->setProperty("paneLoaded", false);
    QTRY_VERIFY_WITH_TIMEOUT(fx.pane() == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallAttempts(), 1); // 只有上面显式 endInstall 的那一次
    QCOMPARE(fx.manager.endInstallCount(), 1);
    QCOMPARE(fx.manager.activeId(), QStringLiteral("other-inst"));
    QCOMPARE(fx.manager.beginCount(), beginAfterOpen);
    QCOMPARE(fx.manager.cancelCount(), 0);
    QCOMPARE(fx.manager.actions().size(), 0);
    fx.assertNoWarnings();
}

// 进程退出时 manager 可能先于 QML 引擎销毁：分区销毁不得访问已消亡的 QObject，也不得释放/取消任务。
void VersionPaneTests::destroyedManagerIsNotTouchedOnDestruction()
{
    QStringList warnings; // 先声明：保证 warnings 晚于 engine 析构，析构期间收到 warnings 也安全。
    QQmlEngine engine;
    QObject::connect(&engine, &QQmlEngine::warnings, [&warnings](const QList<QQmlError> &list) {
        for (const QQmlError &e : list) warnings << e.toString();
    });
    FakeInstances instances;
    FakeFiles files;
    FakeInstaller installer;
    QScopedPointer<FakeManager> manager(new FakeManager);
    manager->setInstaller(&installer);
    engine.rootContext()->setContextProperty(QStringLiteral("instances"), &instances);
    engine.rootContext()->setContextProperty(QStringLiteral("instanceFiles"), &files);
    engine.rootContext()->setContextProperty(QStringLiteral("versionManager"), manager.data());
    engine.rootContext()->setContextProperty(QStringLiteral("versionInstaller"), &installer);

    const QString path = QFINDTESTDATA("versionpane_harness.qml");
    QVERIFY2(path.size() > 0, "versionpane_harness.qml not found");
    QQmlComponent comp(&engine, QUrl::fromLocalFile(path));
    QVERIFY2(comp.status() == QQmlComponent::Ready, qPrintable(QStringLiteral("harness component not ready")));
    QScopedPointer<QQuickWindow> win(qobject_cast<QQuickWindow *>(comp.create()));
    QVERIFY(win);
    win->resize(1180, 900);
    win->show();
    QTest::qWait(120);

    QQuickItem *changeButton = findItem(win->contentItem(), QStringLiteral("versionChangeButton"));
    QVERIFY2(changeButton, "versionChangeButton missing");
    clickItem(win.data(), changeButton);
    QTRY_VERIFY_WITH_TIMEOUT((findItem(win->contentItem(), QStringLiteral("versionInstallPanel")) != nullptr), 5000);
    QCOMPARE(manager->activeId(), QStringLiteral("inst-a"));
    QVERIFY(manager->busy() == false);
    const int endAttemptsBefore = manager->endInstallAttempts();
    QCOMPARE(endAttemptsBefore, 0);

    // 模拟 main.cpp 的成员销毁顺序：versionManager 先于 QQmlApplicationEngine / 窗口销毁。
    manager.reset();
    QVERIFY(manager.isNull());
    win->close();
    win.reset();
    QTest::qWait(120);

    QVERIFY2(warnings.size() == 0, qPrintable(QStringLiteral("QML warnings:\n") + warnings.join(QStringLiteral("\n"))));
}

// 语言热切换：主分区/安装面板失败时保存的是稳定消息快照，切语言后按当前语言重渲染；
// 已忽略的冲突不因切语言重现，归属、选择与已应用状态不变，不重跑安装。
void VersionPaneTests::languageSwitchRetranslatesFailureMessagesPreservingState()
{
    struct RestoreChinese {
        ~RestoreChinese()
        {
            QString ignored;
            i18n::selectLanguage(QStringLiteral("zh_CN"), &ignored);
        }
    } restore;
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));

    VersionPaneFixture fx(true);
    fx.manager.setStableMessages(true);
    QVERIFY2(fx.load(), "harness load failed");
    QQuickItem *pane = fx.pane();
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionRow-minecraft") != nullptr, 5000);

    // 1) 行操作失败：主分区捕获稳定消息快照，不保存一次性译文。
    const bool refused = call3(pane, "runAction", QStringLiteral("remove"), QStringLiteral("minecraft"), QString()).toBool();
    QVERIFY2(!refused, "removing minecraft must be refused");
    QVERIFY(fx.item("versionStatusLabel")->isVisible());
    const QString minecraftErrorZh = i18n::message(QStringLiteral("components.error.minecraft_required")).render();
    QCOMPARE(fx.itemText("versionStatusLabel"), minecraftErrorZh);
    QCOMPARE(fx.manager.errorOwnerId(), QStringLiteral("inst-a"));
    const int actionsAfterFailure = fx.manager.actions().size();
    const QString loaderBefore = fx.manager.stateValue(QStringLiteral("loaderFamily"));

    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    const QString minecraftErrorEn = i18n::message(QStringLiteral("components.error.minecraft_required")).render();
    QVERIFY2(minecraftErrorEn.contains(QStringLiteral("Base Minecraft")), qPrintable(minecraftErrorEn));
    QTRY_COMPARE(fx.itemText("versionStatusLabel"), minecraftErrorEn);
    QCOMPARE(fx.manager.errorOwnerId(), QStringLiteral("inst-a"));
    QCOMPARE(fx.manager.actions().size(), actionsAfterFailure);
    QCOMPARE(fx.manager.stateValue(QStringLiteral("loaderFamily")), loaderBefore);

    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QTRY_COMPARE(fx.itemText("versionStatusLabel"), minecraftErrorZh);

    // 2) 安装面板应用失败：面板捕获稳定消息快照。
    clickObject(fx, "versionChangeButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") != nullptr, 5000);
    QQuickItem *panel = fx.item("versionInstallPanel");
    QVERIFY(panel && panel->isVisible());
    const int beginBeforeSwitch = fx.manager.beginCount();
    call1(panel, "chooseFamily", 2);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("forge"));
    call1(panel, "chooseOptiFine", 1);
    QTRY_COMPARE(fx.installer.optiFineBuild(), QStringLiteral("HD_U_I6"));
    clickObject(fx, "versionInstallApplyButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallErrorBox")->isVisible(), 3000);
    const QVariantList applyArgs{QStringLiteral("HD_U_I6"), QStringLiteral("Forge")};
    const QString applyErrorZh = i18n::message(QStringLiteral("components.error.optifine_loader_no_compat"), applyArgs).render();
    QCOMPARE(fx.itemText("versionInstallErrorLabel"), applyErrorZh);
    const int applyCountBeforeSwitch = fx.manager.applyCount();
    const QString familyBeforeSwitch = fx.manager.stateValue(QStringLiteral("loaderFamily"));
    const QString optiFineBeforeSwitch = fx.manager.stateValue(QStringLiteral("optiFine"));
    QCOMPARE(fx.manager.applyCount(), 1);

    // 3) 切到英文：面板错误按当前语言重渲染；不重跑安装/应用、不改选择、归属不变。
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    const QString applyErrorEn = i18n::message(QStringLiteral("components.error.optifine_loader_no_compat"), applyArgs).render();
    QVERIFY2(applyErrorEn.contains(QStringLiteral("no publisher compatibility basis")), qPrintable(applyErrorEn));
    QTRY_COMPARE(fx.itemText("versionInstallErrorLabel"), applyErrorEn);
    QCOMPARE(fx.manager.beginCount(), beginBeforeSwitch);
    QCOMPARE(fx.manager.applyCount(), applyCountBeforeSwitch);
    QCOMPARE(fx.manager.stateValue(QStringLiteral("loaderFamily")), familyBeforeSwitch);
    QCOMPARE(fx.manager.stateValue(QStringLiteral("optiFine")), optiFineBeforeSwitch);

    // 三个 FileDialog 的操作标签随热切换变为 Open/Cancel；标题仍按稳定键重译。
    QObject *patchDialogEn = fx.object("versionPatchFileDialog");
    QObject *replaceDialogEn = fx.object("versionReplaceFileDialog");
    QObject *packageDialogEn = fx.object("versionInstallOptiFinePackageDialog");
    QVERIFY(patchDialogEn && replaceDialogEn && packageDialogEn);
    QTRY_COMPARE(patchDialogEn->property("acceptLabel").toString(), QStringLiteral("Open"));
    QTRY_COMPARE(patchDialogEn->property("rejectLabel").toString(), QStringLiteral("Cancel"));
    QTRY_COMPARE(replaceDialogEn->property("acceptLabel").toString(), QStringLiteral("Open"));
    QTRY_COMPARE(replaceDialogEn->property("rejectLabel").toString(), QStringLiteral("Cancel"));
    QTRY_COMPARE(packageDialogEn->property("acceptLabel").toString(), QStringLiteral("Open"));
    QTRY_COMPARE(packageDialogEn->property("rejectLabel").toString(), QStringLiteral("Cancel"));
    QTRY_COMPARE(patchDialogEn->property("title").toString(),
                 QStringLiteral("Add to Minecraft.jar (select local patch)"));
    QTRY_COMPARE(packageDialogEn->property("title").toString(),
                 QStringLiteral("Select the OptiFine local installation package"));

    // 4) 调整选择后旧的冲突原因隐藏；再切语言只重译文本，不得让已隐藏的错误重新出现。
    call1(panel, "chooseFamily", 1);
    QTRY_COMPARE(fx.installer.loaderFamily(), QStringLiteral("fabric"));
    call1(panel, "chooseOptiFine", 0);
    QTRY_VERIFY(!fx.installer.optiFineEnabled());
    QTRY_VERIFY(!fx.item("versionInstallErrorBox")->isVisible());
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QTRY_VERIFY2(!fx.item("versionInstallErrorBox")->isVisible(),
                 qPrintable(fx.itemText("versionInstallErrorLabel")));
    // 切回简中后三个 FileDialog 的操作标签恢复 打开/取消。
    QObject *patchDialogZh = fx.object("versionPatchFileDialog");
    QObject *replaceDialogZh = fx.object("versionReplaceFileDialog");
    QObject *packageDialogZh = fx.object("versionInstallOptiFinePackageDialog");
    QVERIFY(patchDialogZh && replaceDialogZh && packageDialogZh);
    QTRY_COMPARE(patchDialogZh->property("acceptLabel").toString(), QStringLiteral("打开"));
    QTRY_COMPARE(patchDialogZh->property("rejectLabel").toString(), QStringLiteral("取消"));
    QTRY_COMPARE(replaceDialogZh->property("acceptLabel").toString(), QStringLiteral("打开"));
    QTRY_COMPARE(replaceDialogZh->property("rejectLabel").toString(), QStringLiteral("取消"));
    QTRY_COMPARE(packageDialogZh->property("acceptLabel").toString(), QStringLiteral("打开"));
    QTRY_COMPARE(packageDialogZh->property("rejectLabel").toString(), QStringLiteral("取消"));

    // 5) 成功应用后返回：终态提示保存为快照，退出会话释放当前状态后切语言仍可重译。
    clickObject(fx, "versionInstallApplyButton");
    QTRY_COMPARE(fx.manager.applyCount(), applyCountBeforeSwitch + 1);
    QTRY_COMPARE(fx.manager.stateValue(QStringLiteral("loaderFamily")), QStringLiteral("fabric"));
    QVERIFY(fx.item("versionInstallErrorBox") == nullptr || !fx.item("versionInstallErrorBox")->isVisible());
    clickObject(fx, "versionInstallBackButton");
    QTRY_VERIFY_WITH_TIMEOUT(fx.item("versionInstallPanel") == nullptr, 3000);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    const QVariantList appliedArgs{QStringLiteral("Minecraft 1.20.1")};
    const QString appliedZh = i18n::message(QStringLiteral("components.status.components_applied"), appliedArgs).render();
    QTRY_COMPARE(fx.itemText("versionStatusLabel"), appliedZh);
    const int endAttemptsBeforeSwitch = fx.manager.endInstallAttempts();
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    const QString appliedEn = i18n::message(QStringLiteral("components.status.components_applied"), appliedArgs).render();
    QVERIFY2(appliedEn.contains(QStringLiteral("Component applied")), qPrintable(appliedEn));
    QTRY_COMPARE(fx.itemText("versionStatusLabel"), appliedEn);
    QCOMPARE(fx.manager.endInstallAttempts(), endAttemptsBeforeSwitch);
    QCOMPARE(fx.manager.endInstallCount(), 1);
    fx.assertNoWarnings();
}

int main(int argc, char **argv)
{
    // 隔离：临时 HOME/XDG 与固定语言；语言切换测试不读写真实用户目录。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir home;
    if (!home.isValid()) {
        fprintf(stderr, "tst_versionpane: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home.path();
    if (!QDir().mkpath(homePath + QStringLiteral("/share"))
        || !QDir().mkpath(homePath + QStringLiteral("/config"))
        || !QDir().mkpath(homePath + QStringLiteral("/cache"))
        || !QDir().mkpath(homePath + QStringLiteral("/state"))) {
        fprintf(stderr, "tst_versionpane: 无法初始化临时 XDG 目录\n");
        return 2;
    }
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());

    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(
        QStringLiteral("tst_versionpane_%1").arg(QCoreApplication::applicationPid()));

    VersionPaneTests tests;
    const int rc = QTest::qExec(&tests, argc, argv);

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) QDir(appData).removeRecursively();
    return rc;
}

#include "tst_versionpane.moc"




