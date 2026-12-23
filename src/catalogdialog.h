#pragma once

#include "catalog.h"
#include "install.h"
#include "optifinecompat.h"
#include "optifinemeta.h"

#include <QDialog>
#include <memory>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QTimer;

// 浏览官方版本清单，并预览所选版本声明的 Java、游戏文件、资源与依赖。
// 预览只读取版本描述与现有文件：不下载、不安装，也不改动任何现有实例。
// 清单与版本描述通过注入的 CatalogFetch 读取，界面测试因此不联网。
class CatalogDialog : public QDialog {
    Q_OBJECT

public:
    CatalogDialog(const CatalogSetup &setup, const InstallSetup &install,
                  QWidget *parent = nullptr);

    // 安装完成后交给首页的模组放置信息（Forge+OptiFine 组合）；独立安装为空。
    QVector<ModFilePlacement> installedModPlacements() const;

signals:
    // 安装完成后把可启动的版本目录与准备好的 Java 可执行文件交回首页。
    void installed(const QString &versionDirectory, const QString &javaExecutable);
    // 安装进度与来源：首页据此在提示行显示进度，不必等待安装窗口。
    void installStatusChanged(const QString &status);

private:
    void reloadCatalog();
    void fillTree();
    void applyFilter();
    void selectVersion(QTreeWidgetItem *item);
    void reloadLoaders();
    void fillLoaders(const QVector<LoaderCatalog> &catalogs);
    void reloadOptiFine();
    void fillOptiFine(const OptiFineCatalog &catalog, const QString &error);
    void refreshOptiFineUi();
    void renderPreviewDetails();
    void updateInstallAvailability();
    void chooseOptiFinePackage();
    OptiFineSelection currentOptiFine() const;
    const OptiFineBuild *currentOptiFineBuild() const;
    OptiFineCompatibility currentOptiFineCompatibility() const;
    QString optiFineGuidanceText() const;
    void requestPreview();
    LoaderSelection currentLoader() const;
    const CatalogVersion *currentVersion() const;
    void retry();
    void showPreviewLoading();
    void clearPreview();
    void showPreview(const VersionPreview &preview);
    void showPreviewFailure(const VersionPreview &preview);
    void installSelected();
    void startInstall(const InstallRequest &request);
    void retryInstall();
    void recoverLocalFile();
    void recoverOtherSource();
    void recoverMetadata();
    void retryPreviewMetadata();
    void populatePausedFiles();
    void resetRecoveryUi();
    void pollInstallProgress();
    void finishInstall();
    void setInstallStatus(const QString &message, bool attention);
    QString confirmationText(const CatalogVersion &version) const;
    QString progressText() const;
    void setStatus(const QString &message, bool attention);
    QString typeLabel(const CatalogVersion &version) const;

    CatalogSetup config;
    InstallSetup installConfig;
    Catalog catalog;
    VersionPreview currentPreview;
    QString currentVersionId;
    quint64 catalogRequest = 0;
    quint64 previewRequest = 0;
    quint64 loaderRequest = 0;

    OptiFineCatalog optiFineCatalog;
    QString optiFineCatalogError;
    quint64 optiFineRequest = 0;
    // 当前本地安装包核对后的状态：空表示未检查/未选择；problem 非空表示失败原因。
    QString optiFinePackageMessage;
    QString optiFinePackageProblem;
    bool optiFinePackageReady = false;

    QLabel *status;
    QPushButton *retryButton;
    QComboBox *filter;
    QTreeWidget *tree;
    QComboBox *loaderChoice;
    QLabel *loaderStatus;
    QLabel *previewTitle;
    QLabel *previewMeta;
    QLabel *previewJava;
    QLabel *previewDownload;
    QLabel *previewUnknown;
    QPlainTextEdit *previewDetails;
    QComboBox *optiFineChoice;
    QLabel *optiFineStatus;
    QLineEdit *optiFinePackage;
    QPushButton *chooseOptiFineButton;
    QPushButton *installButton;
    QPushButton *retryPreviewMetadataButton;
    QLabel *installStatus;
    QComboBox *pausedFiles;
    QPushButton *recoverLocalButton;
    QPushButton *recoverOtherSourceButton;
    QPushButton *recoverMetadataButton;
    QTimer *installTimer;
    std::shared_ptr<InstallProgressState> installProgress;
    quint64 installRequest = 0;
    bool installing = false;
    bool hasLastRequest = false;
    bool previewAllowMetadataSwitch = false;
    InstallRequest lastRequest;
    QString installSummary;
    InstallResult installResult;
};
