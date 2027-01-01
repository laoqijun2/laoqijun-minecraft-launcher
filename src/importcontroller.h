#pragma once

#include "i18n.h"
#include "import.h"
#include "instances.h"

#include <QFutureWatcher>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QVariantList>
#include <atomic>
#include <functional>
#include <memory>

class QThreadPool;

// 本地导入控制器的构造选项：全部可选，测试用显式路径隔离数据。
// instancesFile/instancesRoot 为空时使用应用数据目录；javaExecutable 为空时沿用 setup.json
// 的引导 Java（没有则系统 java）；readOnboardingJava 为 false 时不读取 setup.json。
struct ImportControllerOptions {
    QString instancesFile;
    QString instancesRoot;
    QString javaExecutable;
    ImportSetup setup;
    bool readOnboardingJava = true;
};

// 本地导入控制器：把 ImportApp 的预览/导入逻辑暴露给 QML 与测试。
// 只复制选定的可写内容（存档、模组、配置），只读内容复用原件、不移动原件；
// 重复导入、失败回滚、取消与实验版压缩包按版本描述补齐都沿用 ImportApp 的语义。
// preview() 同步读取来源（沿用旧导入界面时期的预览语义）；startImport() 在后台线程
// 执行并支持取消，进度经排队回到界面线程。
class ImportController : public QObject {
    Q_OBJECT

    Q_PROPERTY(QString sourcePath READ sourcePath WRITE setSourcePath NOTIFY sourcePathChanged)
    Q_PROPERTY(QString targetName READ targetName WRITE setTargetName NOTIFY targetNameChanged)
    Q_PROPERTY(QString javaExecutable READ javaExecutable WRITE setJavaExecutable NOTIFY javaExecutableChanged)
    Q_PROPERTY(bool previewReady READ previewReady NOTIFY previewChanged)
    Q_PROPERTY(QString previewKind READ previewKind NOTIFY previewChanged)
    Q_PROPERTY(QString previewVersion READ previewVersion NOTIFY previewChanged)
    Q_PROPERTY(QString summary READ summary NOTIFY previewChanged)
    Q_PROPERTY(QString problemsText READ problemsText NOTIFY previewChanged)
    Q_PROPERTY(int problemsLevel READ problemsLevel NOTIFY previewChanged)
    Q_PROPERTY(QStringList problems READ problems NOTIFY previewChanged)
    Q_PROPERTY(QVariantList items READ items NOTIFY itemsChanged)
    Q_PROPERTY(QStringList selectedItems READ selectedItems NOTIFY itemsChanged)
    Q_PROPERTY(QStringList versions READ versions NOTIFY previewChanged)
    Q_PROPERTY(QString selectedVersion READ selectedVersion NOTIFY previewChanged)
    Q_PROPERTY(int copyCount READ copyCount NOTIFY previewChanged)
    Q_PROPERTY(QString copySizeText READ copySizeText NOTIFY previewChanged)
    Q_PROPERTY(int reuseCount READ reuseCount NOTIFY previewChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY previewChanged)
    Q_PROPERTY(bool canImport READ canImport NOTIFY previewChanged)
    Q_PROPERTY(bool importing READ importing NOTIFY importingChanged)
    Q_PROPERTY(QString progressText READ progressText NOTIFY progressChanged)
    Q_PROPERTY(int progressCurrent READ progressCurrent NOTIFY progressChanged)
    Q_PROPERTY(int progressTotal READ progressTotal NOTIFY progressChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString resultText READ resultText NOTIFY resultChanged)
    Q_PROPERTY(QString error READ error NOTIFY resultChanged)
    Q_PROPERTY(bool canceled READ canceled NOTIFY resultChanged)
    Q_PROPERTY(bool imported READ imported NOTIFY resultChanged)
    Q_PROPERTY(QString importedInstanceId READ importedInstanceId NOTIFY resultChanged)
    Q_PROPERTY(QString importedInstanceName READ importedInstanceName NOTIFY resultChanged)

public:
    explicit ImportController(const ImportControllerOptions &options = {}, QObject *parent = nullptr);
    ~ImportController() override;

    // ---- 接缝 ----
    void setImportSetup(const ImportSetup &setup);
    // 导入使用的 Java：主程序可注入 instances.effectiveJavaExecutable()，测试直接设置。
    void setJavaExecutableProvider(std::function<QString()> provider);
    // 导入成功后的联动回调（主程序接到 InstancesController::onInstanceImported）。
    void setOnImported(std::function<void(const QString &instanceId)> handler);

    QString sourcePath() const { return m_sourcePath; }
    QString targetName() const { return m_targetName; }
    QString javaExecutable() const { return m_javaExecutable; }
    QString effectiveJavaExecutable() const;
    bool previewReady() const { return m_previewReady; }
    QString previewKind() const { return m_previewKind; }
    QString previewVersion() const { return m_previewVersion; }
    QString summary() const { return m_summary.render(); }
    QString problemsText() const { return m_problemsText.render(); }
    int problemsLevel() const { return m_problemsLevel; }
    QStringList problems() const { return m_problems; }
    QVariantList items() const { return m_items; }
    QStringList selectedItems() const { return m_selectedItems; }
    QStringList versions() const { return m_versions; }
    QString selectedVersion() const { return m_selectedVersion; }
    int copyCount() const { return m_copyCount; }
    QString copySizeText() const { return m_copySizeText; }
    int reuseCount() const { return m_reuseCount; }
    int pendingCount() const { return m_pendingCount; }
    bool canImport() const;
    bool importing() const { return m_importing; }
    QString progressText() const { return m_progressText.render(); }
    int progressCurrent() const { return m_progressCurrent; }
    int progressTotal() const { return m_progressTotal; }
    QString statusText() const { return m_statusText.render(); }
    QString resultText() const { return m_resultText.render(); }
    QString error() const { return m_error.render(); }
    bool canceled() const { return m_canceled; }
    bool imported() const { return m_imported; }
    QString importedInstanceId() const { return m_importedInstanceId; }
    QString importedInstanceName() const { return m_importedInstanceName; }

public slots:
    // 清空来源、预览与结果（打开导入对话框时调用）。
    Q_INVOKABLE void reset();
    Q_INVOKABLE void setSourcePath(const QString &path);
    Q_INVOKABLE void setTargetName(const QString &name);
    Q_INVOKABLE void setJavaExecutable(const QString &path);
    // 预览当前来源；成功返回 true 并更新摘要/可复制项/可导入判断，失败在 error 与 problemsText 说明。
    Q_INVOKABLE bool preview();
    Q_INVOKABLE bool chooseVersion(const QString &versionDirectory);
    Q_INVOKABLE void setItemSelected(const QString &relativePath, bool selected);
    Q_INVOKABLE void startImport();
    Q_INVOKABLE void cancelImport();

signals:
    void sourcePathChanged();
    void targetNameChanged();
    void javaExecutableChanged();
    void previewChanged();
    void itemsChanged();
    void importingChanged();
    void progressChanged();
    void statusChanged();
    void resultChanged();
    // 语言切换只刷新已保存的文案显示；不是新预览/导入结果，不触发 maybeSuggest 等业务处理。
    void retranslated();
    // 导入成功（实例已建立）；主程序可据此刷新实例列表。
    // 注意：信号名不能与 imported 属性读取函数同名，否则 QObject::connect/QSignalSpy 无法取地址。
    void instanceImported(const QString &instanceId);
    void importFinished(bool ok);

private:
    bool runPreview();
    void refreshItemState();
    void refreshPreviewQuietly();
    void importJobFinished();
    void setStatus(const i18n::Message &text);

    InstanceStore m_store;
    ImportApp m_app;
    QThreadPool *m_pool = nullptr;
    QFutureWatcher<ImportApp::Result> m_importWatcher;
    ImportSetup m_setup;
    std::function<QString()> m_javaProvider;
    std::function<void(const QString &)> m_onImported;
    std::shared_ptr<std::atomic_bool> m_cancelFlag;
    ImportPreview m_preview;
    QSet<QString> m_selected;
    QVariantList m_items;
    QStringList m_selectedItems;
    QString m_sourcePath;
    QString m_targetName;
    QString m_javaExecutable;
    QString m_previewKind;
    QString m_previewVersion;
    i18n::Message m_summary;
    i18n::Message m_problemsText;
    QStringList m_problems;
    QStringList m_versions;
    QString m_selectedVersion;
    QString m_copySizeText;
    i18n::Message m_statusText;
    i18n::Message m_progressText;
    i18n::Message m_resultText;
    i18n::Message m_error;
    QString m_importedInstanceId;
    QString m_importedInstanceName;
    int m_problemsLevel = 0;
    int m_copyCount = 0;
    int m_reuseCount = 0;
    int m_pendingCount = 0;
    qint64 m_copyBytes = 0;
    int m_progressCurrent = 0;
    int m_progressTotal = 0;
    bool m_previewReady = false;
    bool m_importing = false;
    bool m_canceled = false;
    bool m_imported = false;
    bool m_destroying = false;
};
