#pragma once

#include "moddeps.h"

#include <QDialog>
#include <QFutureWatcher>

class QCloseEvent;
class QLabel;
class QPushButton;
class QTreeWidget;

// 玩家可见的模组前置库预览/确认窗口。与命令行共用 ModDependencyApp：
// 选择模组 JAR 后先显示所选模组、Fabric Loader、游戏版本、Java 与前置库的清单，
// 区分已满足、待下载、无法确认来源、冲突与声明不完整；只有全部待处理项关闭且
// 已知来源的依赖核对通过后，「确认添加并补齐前置库」才可用。
class ModDependencyDialog : public QDialog {
    Q_OBJECT

public:
    ModDependencyDialog(const ModDependencySetup &setup, const ModDependencyTarget &target,
                        const QString &instanceName = {}, QWidget *parent = nullptr);

    // 设置要添加的模组文件并开始预览；不修改实例模组目录。
    void setModFiles(const QStringList &files);
    QStringList modFiles() const { return selected; }
    const ModDependencyPreview &preview() const { return current; }
    bool previewReady() const { return previewDone; }
    bool wasInstalled() const { return installedOk; }
    ModDependencyInstallResult result() const { return installResult; }

    void reject() override;

signals:
    void previewFinished();
    void installed(const ModDependencyInstallResult &result);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void chooseFiles();
    void startPreview(const QStringList &files);
    void updateView();
    void startInstall();
    void setStatus(const QString &text, bool attention = false);

    ModDependencyApp app;
    ModDependencyTarget target;
    QString instanceName;
    QStringList selected;
    ModDependencyPreview current;
    ModDependencyInstallResult installResult;
    quint64 previewEpoch = 0;
    quint64 installEpoch = 0;
    bool previewDone = false;
    bool installing = false;
    bool installedOk = false;

    QLabel *targetLabel;
    QLabel *status;
    QLabel *summary;
    QTreeWidget *modTable;
    QTreeWidget *depTable;
    QPushButton *chooseButton;
    QPushButton *confirmButton;
    QPushButton *cancelButton;
};
