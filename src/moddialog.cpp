#include "moddialog.h"
#include "theme.h"

#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {

QString humanBytes(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("未知大小");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

QTreeWidget *makeTable(const QStringList &headers, const QString &objectName, QWidget *parent)
{
    auto *table = new QTreeWidget(parent);
    table->setObjectName(objectName);
    table->setColumnCount(headers.size());
    table->setHeaderLabels(headers);
    table->setRootIsDecorated(false);
    table->setAlternatingRowColors(true);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setFocusPolicy(Qt::NoFocus);
    table->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    for (int index = 1; index < headers.size() - 1; ++index)
        table->header()->setSectionResizeMode(index, QHeaderView::ResizeToContents);
    table->header()->setSectionResizeMode(headers.size() - 1, QHeaderView::Stretch);
    return table;
}

}  // namespace

ModDependencyDialog::ModDependencyDialog(const ModDependencySetup &setup,
                                         const ModDependencyTarget &target,
                                         const QString &instanceName, QWidget *parent)
    : QDialog(parent), app(setup), target(target), instanceName(instanceName)
{
    setObjectName(QStringLiteral("modDialog"));
    setWindowTitle(instanceName.isEmpty() ? QStringLiteral("添加模组与前置库")
                                          : QStringLiteral("添加模组与前置库 — %1").arg(instanceName));
    setMinimumWidth(960);
    setMinimumHeight(580);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 20, 22, 18);
    layout->setSpacing(10);

    auto *title = new QLabel(QStringLiteral("添加模组与前置库"), this);
    title->setStyleSheet(QStringLiteral("font-size:18px;font-weight:600;"));
    layout->addWidget(title);
    targetLabel = new QLabel(this);
    targetLabel->setObjectName(QStringLiteral("modTarget"));
    targetLabel->setWordWrap(true);
    targetLabel->setStyleSheet(kde_theme::paletteTextStyle(QPalette::Mid, ""));
    layout->addWidget(targetLabel);

    auto *modHeader = new QHBoxLayout;
    auto *modCaption = new QLabel(QStringLiteral("所选模组"), this);
    modCaption->setStyleSheet(QStringLiteral("font-weight:600;"));
    modHeader->addWidget(modCaption);
    modHeader->addStretch(1);
    chooseButton = new QPushButton(QStringLiteral("选择模组文件…"), this);
    chooseButton->setObjectName(QStringLiteral("modChooseFiles"));
    chooseButton->setToolTip(QStringLiteral("选择一个或多个 Fabric 模组（.jar）；只读取声明，不修改原文件"));
    modHeader->addWidget(chooseButton);
    layout->addLayout(modHeader);

    modTable = makeTable({QStringLiteral("状态"), QStringLiteral("模组"), QStringLiteral("版本"),
                          QStringLiteral("文件"), QStringLiteral("说明")},
                         QStringLiteral("modFiles"), this);
    modTable->setMinimumHeight(96);
    layout->addWidget(modTable, 1);

    auto *depCaption = new QLabel(QStringLiteral("组件与前置库"), this);
    depCaption->setStyleSheet(QStringLiteral("font-weight:600;"));
    layout->addWidget(depCaption);
    depTable = makeTable({QStringLiteral("状态"), QStringLiteral("组件"), QStringLiteral("版本"),
                          QStringLiteral("来源"), QStringLiteral("要求"), QStringLiteral("说明")},
                         QStringLiteral("modEntries"), this);
    depTable->setMinimumHeight(140);
    layout->addWidget(depTable, 2);

    summary = new QLabel(this);
    summary->setObjectName(QStringLiteral("modSummary"));
    summary->setWordWrap(true);
    layout->addWidget(summary);
    status = new QLabel(this);
    status->setObjectName(QStringLiteral("modStatus"));
    status->setWordWrap(true);
    layout->addWidget(status);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    cancelButton = new QPushButton(QStringLiteral("取消"), this);
    cancelButton->setObjectName(QStringLiteral("modCancel"));
    cancelButton->setMinimumSize(96, 38);
    confirmButton = new QPushButton(QStringLiteral("确认添加并补齐前置库"), this);
    confirmButton->setObjectName(QStringLiteral("modConfirm"));
    confirmButton->setMinimumSize(190, 38);
    confirmButton->setEnabled(false);
    buttons->addWidget(cancelButton);
    buttons->addWidget(confirmButton);
    layout->addLayout(buttons);

    connect(chooseButton, &QPushButton::clicked, this, &ModDependencyDialog::chooseFiles);
    connect(cancelButton, &QPushButton::clicked, this, &ModDependencyDialog::reject);
    connect(confirmButton, &QPushButton::clicked, this, &ModDependencyDialog::startInstall);

    targetLabel->setText(QStringLiteral("实例 mods 目录：%1").arg(target.modsDirectory));
    setStatus(QStringLiteral("请选择要添加的模组文件；预览不会修改实例。"));
    updateView();
}

void ModDependencyDialog::setModFiles(const QStringList &files)
{
    selected = files;
    previewDone = false;
    installedOk = false;
    current = ModDependencyPreview{};
    installResult = ModDependencyInstallResult{};
    ++previewEpoch;
    if (files.isEmpty()) {
        setStatus(QStringLiteral("尚未选择模组文件。"));
        updateView();
        emit previewFinished();
        return;
    }
    setStatus(QStringLiteral("正在读取模组声明并核对兼容的前置库…"));
    updateView();
    startPreview(files);
}

void ModDependencyDialog::chooseFiles()
{
    const auto start = target.modsDirectory.isEmpty()
        ? QDir::homePath()
        : QFileInfo(target.modsDirectory).absolutePath();
    const auto files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择要添加的模组"), start,
        QStringLiteral("Fabric 模组 (*.jar);;所有文件 (*)"));
    if (!files.isEmpty()) setModFiles(files);
}

void ModDependencyDialog::startPreview(const QStringList &files)
{
    const auto epoch = previewEpoch;
    auto *watcher = new QFutureWatcher<ModDependencyPreview>(this);
    connect(watcher, &QFutureWatcher<ModDependencyPreview>::finished, this,
            [this, watcher, epoch]() {
                const auto result = watcher->result();
                watcher->deleteLater();
                if (epoch != previewEpoch) return;
                current = result;
                previewDone = true;
                if (current.ok) {
                    setStatus(current.hasBlocking()
                                  ? QStringLiteral("存在待处理项：请先按说明处理，当前不会写入任何文件。")
                                  : QStringLiteral("预览完成。确认后会按清单添加所选模组并补齐缺少的前置库。"));
                } else {
                    setStatus(QStringLiteral("预览失败：%1").arg(current.error), true);
                }
                updateView();
                emit previewFinished();
            });
    watcher->setFuture(QtConcurrent::run([application = app, target = target, files]() {
        return application.preview(target, files);
    }));
}

void ModDependencyDialog::startInstall()
{
    if (installing || !previewDone || !current.ok || current.hasBlocking()) return;
    installing = true;
    ++installEpoch;
    const auto epoch = installEpoch;
    setStatus(QStringLiteral("正在核对来源、下载缺少的前置库并写入实例 mods 目录…"));
    updateView();
    auto *watcher = new QFutureWatcher<ModDependencyInstallResult>(this);
    connect(watcher, &QFutureWatcher<ModDependencyInstallResult>::finished, this,
            [this, watcher, epoch]() {
                const auto result = watcher->result();
                watcher->deleteLater();
                if (epoch != installEpoch) return;
                installing = false;
                installResult = result;
                if (result.ok) {
                    installedOk = true;
                    setStatus(result.added > 0
                                  ? QStringLiteral("已完成：新增 %1 个文件，下载前置库 %2 个。")
                                        .arg(result.added)
                                        .arg(result.downloaded)
                                  : QStringLiteral("所选模组与前置库已就绪，没有需要写入的文件。"));
                    updateView();
                    emit installed(result);
                    accept();
                } else {
                    setStatus(QStringLiteral("未完成：%1").arg(result.error), true);
                    updateView();
                }
            });
    watcher->setFuture(QtConcurrent::run([application = app, preview = current]() {
        return application.confirm(preview);
    }));
}

void ModDependencyDialog::updateView()
{
    targetLabel->setText(
        QStringLiteral("实例：%1")
            .arg(instanceName.isEmpty() ? QStringLiteral("（未命名）") : instanceName));
    if (previewDone && current.ok && !current.gameVersion.isEmpty()) {
        QString text = QStringLiteral("目标：Minecraft %1").arg(current.gameVersion);
        if (!current.loaderName.isEmpty())
            text += QStringLiteral(" · %1 %2").arg(current.loaderName, current.loaderVersion);
        else
            text += QStringLiteral(" · 未安装模组加载器");
        if (current.javaMajor > 0) {
            text += QStringLiteral(" · Java %1").arg(current.javaVersion.isEmpty()
                                                         ? QString::number(current.javaMajor)
                                                         : current.javaVersion);
        }
        text += QStringLiteral(" · mods：%1").arg(current.modsDirectory);
        targetLabel->setText(text);
    } else if (!previewDone) {
        targetLabel->setText(QStringLiteral("实例 mods 目录：%1").arg(target.modsDirectory));
    }

    modTable->clear();
    for (const auto &chosen : current.chosenMods) {
        const auto name = chosen.info.name.isEmpty() ? chosen.info.fileName : chosen.info.name;
        auto *item = new QTreeWidgetItem(
            {modChosenActionLabel(chosen.action), name, chosen.info.version,
             chosen.info.fileName, chosen.note});
        item->setToolTip(4, chosen.note);
        modTable->addTopLevelItem(item);
    }

    depTable->clear();
    for (const auto &entry : current.entries) {
        const auto name = entry.id == entry.name
            ? entry.name
            : QStringLiteral("%1（%2）").arg(entry.name, entry.id);
        QString note = entry.note;
        if (entry.installable)
            note = QStringLiteral("文件 %1（%2）").arg(entry.fileName, humanBytes(entry.size))
                + (note.isEmpty() ? QString() : QStringLiteral(" · ") + note);
        auto *item = new QTreeWidgetItem(
            {modDependencyStateLabel(entry.state), name, entry.version, entry.source,
             entry.constraints.join(QStringLiteral("；")), note});
        item->setToolTip(5, note);
        depTable->addTopLevelItem(item);
    }

    if (!previewDone) {
        summary->setText(selected.isEmpty() ? QStringLiteral("尚未选择模组文件")
                                            : QStringLiteral("正在预览…"));
        confirmButton->setEnabled(false);
        confirmButton->setText(QStringLiteral("确认添加并补齐前置库"));
        chooseButton->setEnabled(!installing);
        cancelButton->setEnabled(!installing);
        return;
    }
    if (!current.ok) {
        summary->setText(QStringLiteral("无法预览：%1").arg(current.error));
        confirmButton->setEnabled(false);
        chooseButton->setEnabled(!installing);
        cancelButton->setEnabled(!installing);
        return;
    }
    if (current.hasBlocking()) {
        int pending = 0;
        for (const auto &chosen : current.chosenMods)
            if (chosen.blocking) ++pending;
        for (const auto &entry : current.entries)
            if (entry.blocking) ++pending;
        summary->setText(QStringLiteral("有 %1 项待处理，确认按钮不可用；不会猜测版本或覆盖已有文件。")
                             .arg(pending));
        confirmButton->setEnabled(false);
        confirmButton->setText(QStringLiteral("存在待处理项"));
    } else if (!current.hasChanges()) {
        summary->setText(QStringLiteral("所选模组与前置库已满足，无需写入；可放行确认。"));
        confirmButton->setEnabled(!installing);
        confirmButton->setText(QStringLiteral("确认（无需写入）"));
    } else {
        QStringList parts;
        if (current.modsToAdd() > 0)
            parts << QStringLiteral("添加 %1 个模组").arg(current.modsToAdd());
        if (current.dependenciesToDownload() > 0) {
            parts << QStringLiteral("下载 %1 个前置库（%2）")
                         .arg(current.dependenciesToDownload())
                         .arg(humanBytes(current.downloadBytes()));
        }
        QString text = QStringLiteral("安装清单：%1").arg(parts.join(QStringLiteral("，")));
        if (current.pendingVerificationCount() > 0) {
            text += QStringLiteral("；确认后核对 %1 项候选 JAR 声明/待核实依赖，通过后才写入实例")
                        .arg(current.pendingVerificationCount());
        }
        summary->setText(text);
        confirmButton->setEnabled(!installing);
        confirmButton->setText(QStringLiteral("确认添加并补齐前置库"));
    }
    chooseButton->setEnabled(!installing);
    cancelButton->setEnabled(!installing);
}

void ModDependencyDialog::setStatus(const QString &text, bool attention)
{
    status->setText(text);
    status->setStyleSheet(attention ? kde_theme::semanticTextStyle(kde_theme::SemanticColor::Error, "")
                                    : kde_theme::paletteTextStyle(QPalette::Mid, ""));
}

void ModDependencyDialog::reject()
{
    if (installing) return;
    QDialog::reject();
}

void ModDependencyDialog::closeEvent(QCloseEvent *event)
{
    if (installing) {
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}
