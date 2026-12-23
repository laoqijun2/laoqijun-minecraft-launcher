#include "catalogdialog.h"

#include "loader.h"
#include "optifineinstall.h"

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QtConcurrentRun>
#include <QVBoxLayout>

namespace {

QString sizeText(qint64 bytes)
{
    if (bytes < 0) return QStringLiteral("未知");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    static const char *units[] = {"KB", "MB", "GB", "TB"};
    double value = bytes;
    int unit = -1;
    while (value >= 1024 && unit < 3) {
        value /= 1024;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', 1).arg(QString::fromLatin1(units[unit]));
}

QString categoryLine(const PreviewCategory &category, const VersionPreview &preview)
{
    if (category.count == 0 && category.bytes <= 0)
        return QStringLiteral("%1：版本未声明").arg(category.name);
    QStringList parts;
    parts << (category.count > 0 ? QStringLiteral("%1 项").arg(category.count)
                                 : QStringLiteral("数量未知"));
    parts << (category.bytes < 0 ? QStringLiteral("大小未知") : sizeText(category.bytes));
    if (category.reusable > 0)
        parts << QStringLiteral("可复用 %1 项（%2）")
                     .arg(category.reusable)
                     .arg(sizeText(category.reusableBytes));
    if (category.unknown > 0) parts << QStringLiteral("%1 项未确定").arg(category.unknown);
    QString extra;
    if (category.name == QStringLiteral("客户端") && !preview.clientPath.isEmpty())
        extra = QFileInfo(preview.clientPath).fileName();
    else if (category.name == QStringLiteral("资源索引") && !preview.assetIndexId.isEmpty())
        extra = QLatin1Char('#') + preview.assetIndexId;
    else if (category.name == QStringLiteral("日志配置") && !preview.loggingPath.isEmpty())
        extra = QFileInfo(preview.loggingPath).fileName();
    return QStringLiteral("%1%2：%3")
        .arg(category.name, extra.isEmpty() ? QString() : QStringLiteral("（%1）").arg(extra),
             parts.join(QStringLiteral(" · ")));
}

// 加载器与前置库分开说明：Fabric API 与 Quilt 标准库（QSL）都不随加载器安装。
QString loaderPrerequisiteNote(const QString &family, bool confirmation)
{
    if (family == QStringLiteral("Fabric Loader")) {
        return confirmation
            ? QStringLiteral("Fabric API：前置库，不随加载器安装；需要时在模组依赖中补齐")
            : QStringLiteral(
                  "Fabric API：前置库，不随加载器安装；需要它的模组会在依赖补齐时单独判断。");
    }
    if (family == QStringLiteral("Quilt Loader")) {
        return confirmation
            ? QStringLiteral("Quilt 标准库（QSL）：前置库，不随 Quilt Loader 安装；"
                             "需要时在模组依赖中补齐")
            : QStringLiteral(
                  "Quilt 标准库（QSL）：前置库，不随 Quilt Loader 安装；需要它的模组会在"
                  "依赖补齐时单独判断。");
    }
    if (family == QStringLiteral("Forge")) {
        return confirmation
            ? QStringLiteral("Forge 安装器：由启动器在隔离暂存目录自动运行，无需另行操作"
                             "安装器；安装器需要自带经典 zlib 的 Java 运行时（如 Temurin 17）")
            : QStringLiteral(
                  "Forge 安装器：安装时由启动器在隔离暂存目录自动运行，无需另行操作安装器；"
                  "安装器需要自带经典 zlib 的 Java 运行时（如 Temurin 17）。");
    }
    if (family == QStringLiteral("LiteLoader")) {
        return confirmation
            ? QStringLiteral("LiteLoader 模组（.litemod）：不随加载器安装；"
                             "需要时放入实例的 mods 目录")
            : QStringLiteral("LiteLoader 模组（.litemod）：不随 LiteLoader 安装；"
                             "需要时由玩家放入实例的 mods 目录。");
    }
    if (family == QStringLiteral("Legacy Fabric")) {
        return confirmation
            ? QStringLiteral("Legacy Fabric API：前置库，不随 Legacy Fabric 安装；"
                             "需要时在模组依赖中补齐")
            : QStringLiteral(
                  "Legacy Fabric API：前置库，不随 Legacy Fabric 安装；需要它的模组会在"
                  "依赖补齐时单独判断。");
    }
    if (family == QStringLiteral("NeoForge") || family == QStringLiteral("Forge")) {
        return confirmation
            ? QStringLiteral("模组前置库：不随 %1 安装；需要时在模组依赖中补齐").arg(family)
            : QStringLiteral("模组前置库：不随 %1 安装；需要它的模组会在依赖补齐时单独判断。")
                  .arg(family);
    }
    return confirmation
        ? QStringLiteral("模组前置库：不随加载器安装；需要时在模组依赖中补齐")
        : QStringLiteral("模组前置库：不随加载器安装；需要它的模组会在依赖补齐时单独判断。");
}

QString optiFineShortName(const OptiFineBuild &build)
{
    auto name = build.displayName.trimmed();
    if (name.startsWith(QStringLiteral("OptiFine "), Qt::CaseInsensitive))
        name = name.mid(QStringLiteral("OptiFine ").size()).trimmed();
    return name.isEmpty() ? build.build : name;
}

QString optiFineBlockText(const OptiFineCompatibility &compat)
{
    auto text = compat.summary.isEmpty() ? optiFineCompatibilityLabel(compat.status)
                                         : compat.summary;
    if (!compat.reason.isEmpty()) text += QStringLiteral("：") + compat.reason;
    if (!compat.alternatives.isEmpty())
        text += QStringLiteral(" 可选替代：") + compat.alternatives.join(QStringLiteral("；"));
    return text;
}

} // namespace

CatalogDialog::CatalogDialog(const CatalogSetup &setup, const InstallSetup &install,
                             QWidget *parent)
    : QDialog(parent)
    , config(setup)
    , installConfig(install)
{
    setObjectName(QStringLiteral("catalogDialog"));
    setWindowTitle(QStringLiteral("浏览官方版本"));
    // 非模态：版本清单取数期间，首页仍可操作。
    setModal(false);
    resize(1020, 680);
    setMinimumSize(860, 560);
    setStyleSheet(R"(
        QDialog#catalogDialog { background: #101718; }
        QLabel { color: #dcebe8; }
        QTreeWidget { background: #141d1f; color: #e2efeb; border: 1px solid #324244;
                      border-radius: 8px; alternate-background-color: #172123; }
        QTreeWidget::item { padding: 5px 4px; }
        QTreeWidget::item:selected { background: #276952; color: #effff9; }
        QHeaderView::section { background: #1b2729; color: #9fb4b2; border: none;
                               padding: 7px 6px; font-size: 13px; }
        QComboBox { background: #182224; color: #e2efeb; border: 1px solid #324244;
                    border-radius: 8px; padding: 0 10px; font-size: 13px; }
        QComboBox QAbstractItemView { background: #182224; color: #e2efeb;
                                      selection-background-color: #276952; }
        QPlainTextEdit { background: #121b1d; color: #dcece9; border: 1px solid #2c3c3e;
                         border-radius: 8px; padding: 8px; font-size: 13px; }
        QPushButton { color: #ecf5f3; font-size: 14px; font-weight: 500;
                      background: #243133; border: 1px solid #3a4b4d; border-radius: 9px; }
        QPushButton:hover { background: #304344; }
        QPushButton#retryCatalog { color: #092b25; background: #6be1b1;
                                   border: 2px solid transparent; font-weight: 600; }
        QPushButton#retryCatalog:hover { background: #8cebc7; }
    )");

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(26, 22, 26, 22);
    layout->setSpacing(14);

    auto *head = new QHBoxLayout;
    head->setSpacing(12);
    auto *heading = new QLabel(QStringLiteral("浏览官方版本"));
    heading->setStyleSheet(QStringLiteral("color:#f2f7f6;font-size:22px;font-weight:700;"));
    auto *subtitle = new QLabel(QStringLiteral("来自 Mojang 官方版本清单，版本标识保持原样"));
    subtitle->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:13px;"));
    head->addWidget(heading);
    head->addWidget(subtitle, 0, Qt::AlignBottom);
    head->addStretch();
    layout->addLayout(head);

    auto *columns = new QHBoxLayout;
    columns->setSpacing(18);

    auto *left = new QVBoxLayout;
    left->setSpacing(10);
    auto *filterRow = new QHBoxLayout;
    filterRow->setSpacing(10);
    auto *filterLabel = new QLabel(QStringLiteral("版本类型"));
    filterLabel->setStyleSheet(QStringLiteral("color:#a9bdbb;font-size:13px;"));
    filter = new QComboBox;
    filter->setObjectName(QStringLiteral("versionFilter"));
    filter->addItem(QStringLiteral("全部类型"), QString());
    filter->addItem(QStringLiteral("正式版"), QStringLiteral("release"));
    filter->addItem(QStringLiteral("快照（含预发布与候选）"), QStringLiteral("snapshot"));
    filter->addItem(QStringLiteral("远古 Alpha"), QStringLiteral("old_alpha"));
    filter->addItem(QStringLiteral("远古 Beta"), QStringLiteral("old_beta"));
    filter->setMinimumHeight(34);
    filterRow->addWidget(filterLabel);
    filterRow->addWidget(filter, 1);
    left->addLayout(filterRow);

    status = new QLabel;
    status->setObjectName(QStringLiteral("catalogStatus"));
    status->setWordWrap(true);
    status->setStyleSheet(QStringLiteral("color:#a9bdbb;font-size:13px;"));
    left->addWidget(status);

    retryButton = new QPushButton(QStringLiteral("重试"));
    retryButton->setObjectName(QStringLiteral("retryCatalog"));
    retryButton->setMinimumSize(96, 34);
    retryButton->hide();
    left->addWidget(retryButton, 0, Qt::AlignLeft);

    tree = new QTreeWidget;
    tree->setObjectName(QStringLiteral("versionTree"));
    tree->setColumnCount(2);
    tree->setHeaderLabels({QStringLiteral("版本"), QStringLiteral("类型")});
    tree->setRootIsDecorated(false);
    tree->setUniformRowHeights(true);
    tree->setAlternatingRowColors(true);
    tree->setSelectionMode(QAbstractItemView::SingleSelection);
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    left->addWidget(tree, 1);
    columns->addLayout(left, 3);

    auto *right = new QVBoxLayout;
    right->setSpacing(8);
    previewTitle = new QLabel(QStringLiteral("选择一个版本"));
    previewTitle->setObjectName(QStringLiteral("previewTitle"));
    previewTitle->setStyleSheet(QStringLiteral("color:#f2fbf9;font-size:22px;font-weight:700;"));
    previewMeta = new QLabel(QStringLiteral("左侧列出官方清单中的全部版本；选择后显示安装预览。"));
    previewMeta->setObjectName(QStringLiteral("previewMeta"));
    previewMeta->setWordWrap(true);
    previewMeta->setStyleSheet(QStringLiteral("color:#93a9a7;font-size:13px;"));
    previewJava = new QLabel;
    previewJava->setObjectName(QStringLiteral("previewJava"));
    previewJava->setWordWrap(true);
    previewJava->setStyleSheet(QStringLiteral("color:#dcebe8;font-size:14px;"));
    previewDownload = new QLabel;
    previewDownload->setObjectName(QStringLiteral("previewDownload"));
    previewDownload->setWordWrap(true);
    previewDownload->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:15px;font-weight:600;"));
    previewUnknown = new QLabel;
    previewUnknown->setObjectName(QStringLiteral("previewUnknown"));
    previewUnknown->setWordWrap(true);
    previewUnknown->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:13px;"));
    previewDetails = new QPlainTextEdit;
    previewDetails->setObjectName(QStringLiteral("previewDetails"));
    previewDetails->setReadOnly(true);
    previewDetails->setPlaceholderText(QStringLiteral("预览内容会显示在这里。"));
    installButton = new QPushButton(QStringLiteral("安装此版本"));
    installButton->setObjectName(QStringLiteral("installVersion"));
    installButton->setMinimumSize(132, 40);
    installButton->setCursor(Qt::PointingHandCursor);
    installButton->setToolTip(QStringLiteral("确认一次后下载、校验并安装到启动器管理的目录"));
    installButton->setEnabled(false);
    installButton->hide();
    retryPreviewMetadataButton = new QPushButton(QStringLiteral("仅为版本描述改用其他来源"));
    retryPreviewMetadataButton->setObjectName(QStringLiteral("retryPreviewMetadata"));
    retryPreviewMetadataButton->setMinimumSize(220, 34);
    retryPreviewMetadataButton->setToolTip(
        QStringLiteral("锁定来源没有该版本描述时，仅这一次预览改用另一来源；文件下载设置不变"));
    retryPreviewMetadataButton->hide();
    installStatus = new QLabel;
    installStatus->setObjectName(QStringLiteral("installStatus"));
    installStatus->setWordWrap(true);
    installStatus->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:13px;"));
    auto *installRow = new QHBoxLayout;
    installRow->setSpacing(10);
    installRow->addWidget(installButton, 0);
    installRow->addWidget(installStatus, 1);
    // 锁定来源缺项时，玩家只为暂停的文件或元数据选择恢复方式；
    // 其他文件和之后的安装继续遵守原来的锁定设置。
    pausedFiles = new QComboBox;
    pausedFiles->setObjectName(QStringLiteral("pausedFiles"));
    pausedFiles->setAccessibleName(QStringLiteral("暂停的文件"));
    pausedFiles->setMinimumSize(220, 34);
    pausedFiles->setToolTip(QStringLiteral("选择一个因锁定来源缺项而暂停的文件"));
    pausedFiles->hide();
    recoverLocalButton = new QPushButton(QStringLiteral("选择本地补件…"));
    recoverLocalButton->setObjectName(QStringLiteral("recoverLocalFile"));
    recoverLocalButton->setMinimumSize(132, 34);
    recoverLocalButton->setToolTip(QStringLiteral("选择与清单 SHA1 一致的本地文件补齐这一项"));
    recoverLocalButton->hide();
    recoverOtherSourceButton = new QPushButton(QStringLiteral("仅为该文件临时换源"));
    recoverOtherSourceButton->setObjectName(QStringLiteral("recoverOtherSource"));
    recoverOtherSourceButton->setMinimumSize(160, 34);
    recoverOtherSourceButton->setToolTip(
        QStringLiteral("只为下拉框选中的文件改用另一来源；其他文件与之后的安装仍遵守锁定"));
    recoverOtherSourceButton->hide();
    recoverMetadataButton = new QPushButton(QStringLiteral("仅为元数据改用其他来源"));
    recoverMetadataButton->setObjectName(QStringLiteral("recoverMetadata"));
    recoverMetadataButton->setMinimumSize(184, 34);
    recoverMetadataButton->setToolTip(
        QStringLiteral("锁定来源缺少版本描述/资源索引/Java 清单时，仅这些元数据改用另一来源"));
    recoverMetadataButton->hide();
    auto *recoveryRow = new QHBoxLayout;
    recoveryRow->setSpacing(10);
    recoveryRow->addWidget(pausedFiles);
    recoveryRow->addWidget(recoverLocalButton);
    recoveryRow->addWidget(recoverOtherSourceButton);
    recoveryRow->addWidget(recoverMetadataButton);
    recoveryRow->addStretch();
    installTimer = new QTimer(this);
    installTimer->setInterval(250);
    auto *note = new QLabel(QStringLiteral("预览不会下载或安装文件，也不会改动现有实例。"));
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color:#809290;font-size:12px;"));
    right->addWidget(previewTitle);
    right->addWidget(previewMeta);
    auto *loaderRow = new QHBoxLayout;
    loaderRow->setSpacing(10);
    auto *loaderLabel = new QLabel(QStringLiteral("模组加载器"));
    loaderLabel->setStyleSheet(QStringLiteral("color:#a9bdbb;font-size:13px;"));
    loaderChoice = new QComboBox;
    loaderChoice->setObjectName(QStringLiteral("loaderChoice"));
    loaderChoice->setAccessibleName(QStringLiteral("模组加载器"));
    loaderChoice->addItem(QStringLiteral("原版（不添加加载器）"), QString());
    loaderChoice->setMinimumHeight(34);
    loaderChoice->setToolTip(QStringLiteral("选择与原版游戏一起安装的模组加载器"));
    loaderRow->addWidget(loaderLabel);
    loaderRow->addWidget(loaderChoice, 1);
    right->addLayout(loaderRow);
    loaderStatus = new QLabel;
    loaderStatus->setObjectName(QStringLiteral("loaderStatus"));
    loaderStatus->setWordWrap(true);
    loaderStatus->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:12px;"));
    right->addWidget(loaderStatus);
    auto *optiFineRow = new QHBoxLayout;
    optiFineRow->setSpacing(10);
    auto *optiFineLabel = new QLabel(QStringLiteral("OptiFine"));
    optiFineLabel->setStyleSheet(QStringLiteral("color:#a9bdbb;font-size:13px;"));
    optiFineChoice = new QComboBox;
    optiFineChoice->setObjectName(QStringLiteral("optifineChoice"));
    optiFineChoice->setAccessibleName(QStringLiteral("OptiFine"));
    optiFineChoice->addItem(QStringLiteral("不安装 OptiFine"), QString());
    optiFineChoice->setMinimumHeight(34);
    optiFineChoice->setToolTip(QStringLiteral("选择与当前游戏版本及加载器有发布方兼容依据的 OptiFine 发行版"));
    optiFineRow->addWidget(optiFineLabel);
    optiFineRow->addWidget(optiFineChoice, 1);
    right->addLayout(optiFineRow);
    optiFineStatus = new QLabel;
    optiFineStatus->setObjectName(QStringLiteral("optifineStatus"));
    optiFineStatus->setWordWrap(true);
    optiFineStatus->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:12px;"));
    right->addWidget(optiFineStatus);
    auto *optiFinePackageRow = new QHBoxLayout;
    optiFinePackageRow->setSpacing(10);
    optiFinePackage = new QLineEdit;
    optiFinePackage->setObjectName(QStringLiteral("optifinePackage"));
    optiFinePackage->setAccessibleName(QStringLiteral("OptiFine 安装包"));
    optiFinePackage->setPlaceholderText(QStringLiteral("从 OptiFine 官网下载后选择本地 .jar 安装包"));
    optiFinePackage->setMinimumHeight(34);
    chooseOptiFineButton = new QPushButton(QStringLiteral("选择本地安装包…"));
    chooseOptiFineButton->setObjectName(QStringLiteral("chooseOptifinePackage"));
    chooseOptiFineButton->setMinimumHeight(34);
    optiFinePackageRow->addWidget(optiFinePackage, 1);
    optiFinePackageRow->addWidget(chooseOptiFineButton);
    right->addLayout(optiFinePackageRow);
    optiFinePackage->hide();
    chooseOptiFineButton->hide();
    right->addWidget(previewJava);
    right->addWidget(previewDownload);
    right->addWidget(previewUnknown);
    right->addWidget(retryPreviewMetadataButton, 0, Qt::AlignLeft);
    right->addWidget(previewDetails, 1);
    right->addLayout(installRow);
    right->addLayout(recoveryRow);
    right->addWidget(note);
    columns->addLayout(right, 4);

    layout->addLayout(columns, 1);

    connect(filter, &QComboBox::currentIndexChanged, this, &CatalogDialog::applyFilter);
    connect(tree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current, QTreeWidgetItem *) { selectVersion(current); });
    connect(retryButton, &QPushButton::clicked, this, &CatalogDialog::retry);
    connect(installButton, &QPushButton::clicked, this, &CatalogDialog::installSelected);
    connect(recoverLocalButton, &QPushButton::clicked, this, &CatalogDialog::recoverLocalFile);
    connect(recoverOtherSourceButton, &QPushButton::clicked, this,
            &CatalogDialog::recoverOtherSource);
    connect(recoverMetadataButton, &QPushButton::clicked, this, &CatalogDialog::recoverMetadata);
    connect(retryPreviewMetadataButton, &QPushButton::clicked, this,
            &CatalogDialog::retryPreviewMetadata);
    connect(installTimer, &QTimer::timeout, this, &CatalogDialog::pollInstallProgress);
    connect(loaderChoice, &QComboBox::currentIndexChanged, this, [this] {
        if (!currentVersionId.isEmpty()) {
            refreshOptiFineUi();
            requestPreview();
        }
    });
    connect(optiFineChoice, &QComboBox::currentIndexChanged, this, [this] {
        optiFinePackageMessage.clear();
        optiFinePackageProblem.clear();
        optiFinePackageReady = false;
        refreshOptiFineUi();
    });
    connect(optiFinePackage, &QLineEdit::textChanged, this, [this] {
        optiFinePackageMessage.clear();
        optiFinePackageProblem.clear();
        optiFinePackageReady = false;
        refreshOptiFineUi();
    });
    connect(chooseOptiFineButton, &QPushButton::clicked, this,
            &CatalogDialog::chooseOptiFinePackage);

    reloadCatalog();
}

void CatalogDialog::reloadCatalog()
{
    const quint64 request = ++catalogRequest;
    setStatus(QStringLiteral("正在读取官方版本清单…"), false);
    retryButton->hide();
    tree->clear();
    catalog = {};
    clearPreview();
    auto *watcher = new QFutureWatcher<Catalog>(this);
    connect(watcher, &QFutureWatcher<Catalog>::finished, this, [this, watcher, request] {
        watcher->deleteLater();
        if (request != catalogRequest) return;  // 只接受最近一次取数的结果
        const auto result = watcher->result();
        if (!result.ok()) {
            setStatus(QStringLiteral("无法读取官方版本清单：%1").arg(result.error), true);
            retryButton->show();
            return;
        }
        catalog = result;
        fillTree();
        QString message = QStringLiteral("共 %1 个版本。最新正式版 %2 · 最新快照 %3")
                              .arg(catalog.versions.size())
                              .arg(catalog.latestRelease, catalog.latestSnapshot);
        if (catalog.fromCache) message += QStringLiteral("（使用本地缓存）");
        if (!catalog.notes.isEmpty()) message += QStringLiteral("；%1").arg(catalog.notes.join(QStringLiteral("；")));
        setStatus(message, false);
        retryButton->hide();
    });
    watcher->setFuture(loadCatalog(config.fetch, config.cache, config.source));
}

void CatalogDialog::fillTree()
{
    tree->blockSignals(true);
    tree->clear();
    for (int index = 0; index < catalog.versions.size(); ++index) {
        const auto &version = catalog.versions.at(index);
        auto *item = new QTreeWidgetItem(tree);
        item->setText(0, version.id);
        item->setText(1, typeLabel(version));
        item->setData(0, Qt::UserRole, version.id);
        item->setData(0, Qt::UserRole + 1, index);
        item->setToolTip(0, QStringLiteral("%1 · %2").arg(typeLabel(version), version.releaseTime));
    }
    tree->blockSignals(false);
    applyFilter();
}

void CatalogDialog::applyFilter()
{
    if (!catalog.ok()) return;
    const auto wanted = filter->currentData().toString();
    for (int row = 0; row < tree->topLevelItemCount(); ++row) {
        auto *item = tree->topLevelItem(row);
        const int index = item->data(0, Qt::UserRole + 1).toInt();
        if (index < 0 || index >= catalog.versions.size()) continue;
        item->setHidden(!wanted.isEmpty() && catalog.versions.at(index).type != wanted);
    }
    auto *current = tree->currentItem();
    if (current && current->isHidden()) {
        tree->blockSignals(true);
        tree->setCurrentItem(nullptr);
        tree->clearSelection();
        tree->blockSignals(false);
        clearPreview();
    }
}

QString CatalogDialog::typeLabel(const CatalogVersion &version) const
{
    if (version.type == QStringLiteral("release")) return QStringLiteral("正式版");
    if (version.type == QStringLiteral("old_alpha")) return QStringLiteral("远古 Alpha");
    if (version.type == QStringLiteral("old_beta")) return QStringLiteral("远古 Beta");
    if (version.type == QStringLiteral("snapshot")) {
        static const QRegularExpression preRelease(QStringLiteral("-pre\\d"));
        static const QRegularExpression candidate(QStringLiteral("-rc\\d"));
        if (preRelease.match(version.id).hasMatch()) return QStringLiteral("快照 · 预发布");
        if (candidate.match(version.id).hasMatch()) return QStringLiteral("快照 · 候选");
        return QStringLiteral("快照");
    }
    return version.type;  // 未收录的类型原样显示，不猜测含义
}

void CatalogDialog::selectVersion(QTreeWidgetItem *item)
{
    if (!item) {
        clearPreview();
        return;
    }
    const auto id = item->data(0, Qt::UserRole).toString();
    const int index = item->data(0, Qt::UserRole + 1).toInt();
    if (id.isEmpty() || index < 0 || index >= catalog.versions.size()) return;
    // 同一版本的重试保留「仅为元数据换源」授权；改选版本时回到默认设置。
    const bool sameVersion = (id == currentVersionId);
    currentVersionId = id;
    if (!sameVersion) {
        previewAllowMetadataSwitch = config.allowMetadataSourceSwitch;
        hasLastRequest = false;
        lastRequest = InstallRequest{};
    }
    retryPreviewMetadataButton->hide();
    reloadLoaders();
    reloadOptiFine();
    requestPreview();
}

const CatalogVersion *CatalogDialog::currentVersion() const
{
    for (const auto &version : catalog.versions) {
        if (version.id == currentVersionId) return &version;
    }
    return nullptr;
}

LoaderSelection CatalogDialog::currentLoader() const
{
    const auto data = loaderChoice ? loaderChoice->currentData().toString() : QString();
    if (data.isEmpty()) return {};
    const auto parts = data.split(QLatin1Char('|'));
    LoaderSelection selection;
    if (!parseLoaderKind(parts.value(0), &selection.kind)) return {};
    selection.build = parts.value(1);
    return selection;
}

void CatalogDialog::requestPreview()
{
    const auto *version = currentVersion();
    if (!version) return;
    const quint64 request = ++previewRequest;
    showPreviewLoading();
    const auto loader = currentLoader();
    auto *watcher = new QFutureWatcher<VersionPreview>(this);
    connect(watcher, &QFutureWatcher<VersionPreview>::finished, this,
            [this, watcher, request] {
                watcher->deleteLater();
                // 已切换选择时丢弃旧结果，预览始终对应当前选择。
                if (request != previewRequest) return;
                const auto preview = watcher->result();
                if (preview.loaded)
                    showPreview(preview);
                else
                    showPreviewFailure(preview);
            });
    watcher->setFuture(previewVersion(*version, config.fetch, config.cache, config.reuseRoot,
                                      loader.valid() ? loaderKindKey(loader.kind) : QString(),
                                      loader.build, installConfig.gameRoot,
                                      config.source, previewAllowMetadataSwitch));
}

void CatalogDialog::reloadLoaders()
{
    const quint64 request = ++loaderRequest;
    QSignalBlocker block(loaderChoice);
    while (loaderChoice->count() > 1) loaderChoice->removeItem(1);
    loaderChoice->setCurrentIndex(0);
    loaderStatus->setText(QStringLiteral(
        "正在读取 Fabric、Quilt、Forge、NeoForge、LiteLoader 与 Legacy Fabric 发行版…"));
    loaderStatus->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:12px;"));
    const auto gameVersion = currentVersionId;
    auto *watcher = new QFutureWatcher<QVector<LoaderCatalog>>(this);
    connect(watcher, &QFutureWatcher<QVector<LoaderCatalog>>::finished, this,
            [this, watcher, request, gameVersion] {
                watcher->deleteLater();
                if (request != loaderRequest || gameVersion != currentVersionId) return;
                fillLoaders(watcher->result());
            });
    // 加载器元数据按发布方与来源策略取数：Fabric/Quilt/Forge 只由官方来源提供，
    // 锁定 BMCLAPI 时按 09 规则不请求官方源；NeoForge 官方 Maven 有 BMCLAPI 映射，
    // 因此锁定 BMCLAPI 时仍可取数。玩家授权仅为元数据换源后才请求被锁定的来源。
    const auto allowMetadata = previewAllowMetadataSwitch;
    const auto policy = config.source;
    // 后台任务只使用按值携带的配置：版本浏览器可能在加载器列表返回前关闭并销毁，
    // 任务不能再解引用窗口成员（包括 this）。
    const auto fetch = config.fetch;
    const auto cache = config.cache;
    watcher->setFuture(QtConcurrent::run([fetch, cache, gameVersion, allowMetadata, policy] {
        // 各加载器家族分别取数：一个没有适用发行版时，其他仍可选择。
        const auto gatedFetch = policyLoaderFetch(fetch, policy, allowMetadata);
        QVector<LoaderCatalog> catalogs;
        catalogs.append(loadLoaderCatalog(LoaderKind::Fabric, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::Quilt, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::Forge, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::NeoForge, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::LiteLoader, gameVersion, gatedFetch, cache));
        catalogs.append(loadLoaderCatalog(LoaderKind::LegacyFabric, gameVersion, gatedFetch, cache));
        return catalogs;
    }));
}

void CatalogDialog::fillLoaders(const QVector<LoaderCatalog> &catalogs)
{
    QSignalBlocker block(loaderChoice);
    while (loaderChoice->count() > 1) loaderChoice->removeItem(1);
    loaderChoice->setCurrentIndex(0);
    QStringList statusParts;
    bool anyLoaded = false;
    for (const auto &catalog : catalogs) {
        const auto family = catalog.familyName.isEmpty() ? loaderKindName(catalog.kind)
                                                         : catalog.familyName;
        if (!catalog.loaded || catalog.entries.isEmpty()) {
            auto reason = catalog.error.isEmpty()
                ? QStringLiteral("没有可用的 %1 发行版").arg(family)
                : catalog.error;
            if (!reason.contains(family)) reason = QStringLiteral("%1：%2").arg(family, reason);
            statusParts << reason;
            continue;
        }
        anyLoaded = true;
        // Forge 与 NeoForge 的兼容 OptiFine 构建（如 Forge 47.2.18、NeoForge 47.1.56）
        // 比最新构建旧，需要完整列出才能选到发布方标注的精确配套；Fabric/Quilt 保持
        // 简短的最近列表。
        const bool forgeFamily = catalog.kind == LoaderKind::Forge
            || catalog.kind == LoaderKind::NeoForge;
        const int limit = forgeFamily ? 200 : 25;
        int added = 0;
        for (const auto &entry : catalog.entries) {
            if (added >= limit) break;
            auto label = QStringLiteral("%1 %2").arg(family, entry.build);
            if (entry.recommended) label += QStringLiteral("（推荐）");
            else if (!entry.stable && !forgeFamily)
                label += QStringLiteral("（测试版）");
            loaderChoice->addItem(label,
                                  QStringLiteral("%1|%2").arg(loaderKindKey(catalog.kind),
                                                              entry.build));
            ++added;
        }
        auto text = QStringLiteral("%1：%2 个可用构建").arg(family).arg(catalog.entries.size());
        if (const auto *stable = catalog.latestStable())
            text += QStringLiteral("，%1 %2")
                        .arg(catalog.kind == LoaderKind::Forge ? QStringLiteral("官方推荐")
                                                               : QStringLiteral("最新稳定版"),
                             stable->build);
        if (catalog.kind == LoaderKind::Forge) {
            int required = 0;
            for (const auto &entry : catalog.entries) {
                if (entry.requiredJavaMajor > 0) {
                    required = entry.requiredJavaMajor;
                    break;
                }
            }
            if (required > 0) text += QStringLiteral("，需要 Java %1").arg(required);
            text += QStringLiteral("（安装器需自带经典 zlib 的 Java 运行时）");
        }
        if (catalog.fromCache) text += QStringLiteral("（使用本地缓存）");
        statusParts << text;
    }
    loaderChoice->setCurrentIndex(0);
    loaderStatus->setText(statusParts.join(QStringLiteral("；")));
    loaderStatus->setStyleSheet(anyLoaded ? QStringLiteral("color:#8fa5a4;font-size:12px;")
                                          : QStringLiteral("color:#ffce90;font-size:12px;"));
    refreshOptiFineUi();
}

QVector<ModFilePlacement> CatalogDialog::installedModPlacements() const
{
    return installResult.modPlacements;
}

void CatalogDialog::reloadOptiFine()
{
    const quint64 request = ++optiFineRequest;
    {
        const QSignalBlocker block(optiFineChoice);
        while (optiFineChoice->count() > 1) optiFineChoice->removeItem(1);
        optiFineChoice->setCurrentIndex(0);
    }
    optiFineCatalog = {};
    optiFineCatalogError.clear();
    optiFinePackageMessage.clear();
    optiFinePackageProblem.clear();
    optiFinePackageReady = false;
    if (optiFinePackage) optiFinePackage->clear();
    if (optiFineStatus) {
        optiFineStatus->setText(QStringLiteral("正在读取 OptiFine 官方下载列表…"));
        optiFineStatus->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:12px;"));
    }
    const auto gameVersion = currentVersionId;
    auto *watcher = new QFutureWatcher<OptiFineCatalog>(this);
    connect(watcher, &QFutureWatcher<OptiFineCatalog>::finished, this,
            [this, watcher, request, gameVersion] {
                watcher->deleteLater();
                if (request != optiFineRequest || gameVersion != currentVersionId) return;
                const auto result = watcher->result();
                const auto error = result.error;
                fillOptiFine(result, error);
            });
    watcher->setFuture(QtConcurrent::run([this, gameVersion] {
        OptiFineCatalog result;
        QString error;
        const auto cacheDir = config.cache.directory.isEmpty()
            ? QString()
            : QDir(config.cache.directory).filePath(QStringLiteral("optifine"));
        if (!loadOptiFineCatalog(gameVersion, config.fetch, cacheDir, &result, &error))
            result.error = error;
        return result;
    }));
}

void CatalogDialog::fillOptiFine(const OptiFineCatalog &catalog, const QString &error)
{
    optiFineCatalog = catalog;
    optiFineCatalogError = error;
    {
        const QSignalBlocker block(optiFineChoice);
        while (optiFineChoice->count() > 1) optiFineChoice->removeItem(1);
        optiFineChoice->setCurrentIndex(0);
        for (const auto &build : catalog.builds) {
            auto label = QStringLiteral("OptiFine %1").arg(optiFineShortName(build));
            optiFineChoice->addItem(label, build.build);
        }
    }
    refreshOptiFineUi();
}

OptiFineSelection CatalogDialog::currentOptiFine() const
{
    OptiFineSelection selection;
    if (!optiFineChoice) return selection;
    const auto build = optiFineChoice->currentData().toString();
    selection.enabled = !build.isEmpty();
    selection.build = build;
    selection.packagePath = optiFinePackage ? optiFinePackage->text().trimmed() : QString();
    return selection;
}

const OptiFineBuild *CatalogDialog::currentOptiFineBuild() const
{
    if (!optiFineChoice) return nullptr;
    const auto id = optiFineChoice->currentData().toString();
    if (id.isEmpty()) return nullptr;
    for (const auto &build : optiFineCatalog.builds) {
        if (build.build == id) return &build;
    }
    return nullptr;
}

OptiFineCompatibility CatalogDialog::currentOptiFineCompatibility() const
{
    const auto *build = currentOptiFineBuild();
    if (!build) return {};
    const auto loader = currentLoader();
    return evaluateOptiFineCombination(currentVersionId,
                                       loader.valid() ? loaderKindKey(loader.kind) : QString(),
                                       loader.valid() ? loader.build : QString(), *build,
                                       &optiFineCatalog);
}

QString CatalogDialog::optiFineGuidanceText() const
{
    const auto *build = currentOptiFineBuild();
    if (!build) return QStringLiteral("请先选择一个 OptiFine 发行版");
    return QStringLiteral(
        "未登记允许自动获取 OptiFine 安装包的发布来源。请前往官方下载页 %1 下载与 Minecraft %2 "
        "匹配的 %3，然后选择本地安装包继续；已确认的游戏、加载器、OptiFine 版本与目标目录会保留。")
        .arg(optiFineDownloadsUrl().toString(), build->gameVersion, build->fileName);
}

void CatalogDialog::chooseOptiFinePackage()
{
    const auto current = optiFinePackage->text().trimmed();
    const auto start = current.isEmpty() ? QDir::homePath() : current;
    const auto path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择从 OptiFine 官网取得的本地安装包"), start,
        QStringLiteral("OptiFine 安装包 (*.jar);;所有文件 (*)"));
    if (!path.isEmpty()) optiFinePackage->setText(QDir::toNativeSeparators(path));
}

void CatalogDialog::refreshOptiFineUi()
{
    if (!optiFineChoice || !optiFineStatus) return;
    const auto loader = currentLoader();
    const auto loaderKey = loader.valid() ? loaderKindKey(loader.kind) : QString();
    const auto loaderBuild = loader.valid() ? loader.build : QString();

    // 按当前加载器构建刷新每个 OptiFine 选项的兼容结论标签，保留玩家已选中的项。
    {
        const QSignalBlocker block(optiFineChoice);
        for (int index = 1; index < optiFineChoice->count(); ++index) {
            const auto id = optiFineChoice->itemData(index).toString();
            const OptiFineBuild *build = nullptr;
            for (const auto &candidate : optiFineCatalog.builds) {
                if (candidate.build == id) {
                    build = &candidate;
                    break;
                }
            }
            if (!build) continue;
            const auto compat = evaluateOptiFineCombination(currentVersionId, loaderKey,
                                                            loaderBuild, *build,
                                                            &optiFineCatalog);
            auto label = QStringLiteral("OptiFine %1").arg(optiFineShortName(*build));
            switch (compat.status) {
            case OptiFineCompatibilityStatus::Compatible:
                label += QStringLiteral("（兼容）");
                break;
            case OptiFineCompatibilityStatus::Conflict:
                label += QStringLiteral("（已知冲突）");
                break;
            case OptiFineCompatibilityStatus::Insufficient:
                label += QStringLiteral("（依据不足）");
                break;
            case OptiFineCompatibilityStatus::NotSelected:
                break;
            }
            optiFineChoice->setItemText(index, label);
        }
    }

    const auto selection = currentOptiFine();
    const bool selected = selection.enabled;
    optiFinePackage->setVisible(selected);
    chooseOptiFineButton->setVisible(selected);
    if (currentVersionId.isEmpty()) {
        optiFineStatus->clear();
        optiFinePackageMessage.clear();
        optiFinePackageProblem.clear();
        optiFinePackageReady = false;
        updateInstallAvailability();
        return;
    }
    if (!selected) {
        optiFinePackageMessage.clear();
        optiFinePackageProblem.clear();
        optiFinePackageReady = false;
        if (!optiFineCatalog.loaded) {
            optiFineStatus->setText(
                QStringLiteral("无法读取 OptiFine 官方下载列表：%1；仍可只安装原版或加载器。")
                    .arg(optiFineCatalogError.isEmpty() ? QStringLiteral("未知错误")
                                                        : optiFineCatalogError));
            optiFineStatus->setStyleSheet(QStringLiteral("color:#ffce90;font-size:12px;"));
        } else if (optiFineCatalog.builds.isEmpty()) {
            optiFineStatus->setText(
                QStringLiteral("OptiFine 官方下载页没有为 Minecraft %1 列出兼容的发行版；"
                               "仍可只安装原版或加载器。")
                    .arg(currentVersionId));
            optiFineStatus->setStyleSheet(QStringLiteral("color:#ffce90;font-size:12px;"));
        } else {
            optiFineStatus->setText(
                QStringLiteral("未选择 OptiFine。官方下载页为 Minecraft %1 收录 %2 个发行版；"
                               "选定加载器后再选 OptiFine，会按发布方依据核对组合。")
                    .arg(currentVersionId)
                    .arg(optiFineCatalog.builds.size()));
            optiFineStatus->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:12px;"));
        }
        renderPreviewDetails();
        updateInstallAvailability();
        return;
    }

    const auto *build = currentOptiFineBuild();
    if (!build) {
        optiFineStatus->setText(QStringLiteral("无法确定所选的 OptiFine 发行版，请重新选择"));
        optiFineStatus->setStyleSheet(QStringLiteral("color:#ff9f9f;font-size:12px;"));
        optiFinePackageReady = false;
        renderPreviewDetails();
        updateInstallAvailability();
        return;
    }
    const auto compat = currentOptiFineCompatibility();
    QStringList lines;
    if (!compat.summary.isEmpty()) lines << compat.summary;
    if (!compat.reason.isEmpty()) lines << compat.reason;
    if (!compat.alternatives.isEmpty())
        lines << QStringLiteral("可选替代：") + compat.alternatives.join(QStringLiteral("；"));
    if (!compat.evidence.isEmpty())
        lines << QStringLiteral("依据：") + compat.evidence.join(QStringLiteral("；"));

    optiFinePackageProblem.clear();
    optiFinePackageReady = false;
    // Forge 与 NeoForge 1.20.1 都从实例 mods/ 加载 Forge 兼容模组；组合安装要求
    // 官方安装包带 Forge 模组入口。
    const bool forgeMod = loader.valid()
        && (loader.kind == LoaderKind::Forge || loader.kind == LoaderKind::NeoForge);
    if (!selection.packagePath.isEmpty()) {
        const QFileInfo info(selection.packagePath);
        OptiFinePackage package;
        QString inspectError;
        if (!info.isFile()) {
            optiFinePackageProblem =
                QStringLiteral("找不到所选 OptiFine 安装包：%1").arg(selection.packagePath);
        } else if (!inspectOptiFinePackage(info.absoluteFilePath(), &package, &inspectError)) {
            optiFinePackageProblem = QStringLiteral("无法使用所选安装包：%1").arg(inspectError);
        } else if (!optiFinePackageMatches(package, *build, &inspectError)) {
            optiFinePackageProblem = inspectError;
        } else if (forgeMod && !package.forgeMod) {
            optiFinePackageProblem = QStringLiteral(
                "所选安装包没有 Forge 兼容模组入口（META-INF/mods.toml、ITransformationService 与 "
                "OptiFineForgeTweaker），不能作为 Forge/NeoForge 兼容模组加载；"
                "请使用官方安装包或改选独立安装");
        } else {
            optiFinePackageReady = true;
            optiFinePackageMessage =
                QStringLiteral("已核对本地安装包：%1（%2 字节，SHA1 %3）；开始安装时会再次核对。")
                    .arg(info.fileName())
                    .arg(package.size)
                    .arg(package.sha1);
        }
    } else {
        // 没有新选的本地文件时，只有任务管理缓存里已核对过的官方安装包可以直接复用。
        bool cachedOk = false;
        QString cachedName;
        if (!installConfig.gameRoot.isEmpty()) {
            const auto cachePath =
                QDir(QFileInfo(installConfig.gameRoot).absoluteFilePath())
                    .filePath(QStringLiteral(".launcher/cache/optifine/") + build->fileName);
            if (QFileInfo(cachePath).isFile()) {
                OptiFinePackage cached;
                QString inspectError;
                if (inspectOptiFinePackage(cachePath, &cached, &inspectError)
                    && optiFinePackageMatches(cached, *build, &inspectError)
                    && (!forgeMod || cached.forgeMod)) {
                    cachedOk = true;
                    cachedName = cached.path;
                }
            }
        }
        if (cachedOk) {
            optiFinePackageReady = true;
            optiFinePackageMessage =
                QStringLiteral("将复用任务管理缓存中已核对的官方安装包：%1").arg(cachedName);
        } else {
            optiFinePackageMessage = optiFineGuidanceText();
        }
    }
    if (!optiFinePackageProblem.isEmpty())
        lines << optiFinePackageProblem;
    else if (!optiFinePackageMessage.isEmpty())
        lines << optiFinePackageMessage;
    optiFineStatus->setText(lines.join(QLatin1Char('\n')));
    if (compat.status == OptiFineCompatibilityStatus::Conflict)
        optiFineStatus->setStyleSheet(QStringLiteral("color:#ff9f9f;font-size:12px;"));
    else if (compat.status != OptiFineCompatibilityStatus::Compatible
             || !optiFinePackageProblem.isEmpty() || !optiFinePackageReady)
        optiFineStatus->setStyleSheet(QStringLiteral("color:#ffce90;font-size:12px;"));
    else
        optiFineStatus->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:12px;"));
    renderPreviewDetails();
    updateInstallAvailability();
}

void CatalogDialog::renderPreviewDetails()
{
    if (!previewDetails || !currentPreview.loaded) return;
    QStringList details;
    for (const auto &category : currentPreview.categories)
        details << categoryLine(category, currentPreview);
    if (!currentPreview.loaderFamily.isEmpty() && currentPreview.loaderError.isEmpty()) {
        details << QString();
        details << QStringLiteral("模组加载器");
        details << QStringLiteral("  %1 %2（%3）")
                       .arg(currentPreview.loaderFamily, currentPreview.loaderBuild,
                            currentPreview.loaderFullId);
        details << QStringLiteral("  ") + loaderPrerequisiteNote(currentPreview.loaderFamily, false);
    }
    const auto selection = currentOptiFine();
    details << QString();
    details << QStringLiteral("OptiFine");
    const auto loader = currentLoader();
    if (!selection.enabled) {
        details << QStringLiteral("  不安装 OptiFine");
    } else if (const auto *build = currentOptiFineBuild()) {
        const auto compat = currentOptiFineCompatibility();
        details << QStringLiteral("  %1：%2")
                       .arg(optiFineCompatibilityLabel(compat.status), compat.summary);
        if (!compat.reason.isEmpty()) details << QStringLiteral("  ") + compat.reason;
        for (const auto &evidence : compat.evidence)
            details << QStringLiteral("  依据：") + evidence;
        for (const auto &alternative : compat.alternatives)
            details << QStringLiteral("  替代：") + alternative;
        if (loader.valid()
            && (loader.kind == LoaderKind::Forge || loader.kind == LoaderKind::NeoForge)
            && compat.installable()) {
            details << QStringLiteral("  方式：%1 %2 + OptiFine %3；官方安装包作为 %4 兼容模组"
                                      "放入实例 mods/，不运行独立安装器")
                           .arg(loaderKindName(loader.kind), loader.build, build->build,
                                loaderKindName(loader.kind));
        } else if (!loader.valid() && compat.installable()) {
            details << QStringLiteral("  方式：独立安装，官方安装器写入独立版本目录；"
                                      "不需要模组加载器");
        }
        if (!selection.packagePath.isEmpty())
            details << QStringLiteral("  安装包：%1（本地文件，开始安装时再次核对）")
                           .arg(selection.packagePath);
        else if (optiFinePackageReady)
            details << QStringLiteral("  安装包：复用任务管理的缓存副本");
        else
            details << QStringLiteral("  安装包：待选择本地文件（%1）").arg(build->fileName);
    }
    if (!currentPreview.notes.isEmpty()) {
        details << QString();
        details << QStringLiteral("说明");
        for (const auto &note : currentPreview.notes) details << QStringLiteral("  ") + note;
    }
    previewDetails->setPlainText(details.join(QLatin1Char('\n')));
}

void CatalogDialog::updateInstallAvailability()
{
    if (!installButton) return;
    // 安装进行中：按钮与进度属于那次安装，预览或 OptiFine 刷新不改写「正在安装…」。
    if (installing) return;
    if (!currentPreview.loaded || !installConfig.canInstall()
        || !currentPreview.loaderError.isEmpty()) {
        installButton->hide();
        return;
    }
    installButton->setVisible(true);
    bool allowed = true;
    const auto selection = currentOptiFine();
    if (selection.enabled) {
        const auto compat = currentOptiFineCompatibility();
        if (!compat.installable()) allowed = false;
        else if (!optiFinePackageProblem.isEmpty()) allowed = false;
    }
    installButton->setEnabled(allowed && !installing);
    installButton->setText(QStringLiteral("安装此版本"));
}

void CatalogDialog::retryPreviewMetadata()
{
    if (!currentPreview.gated && !retryPreviewMetadataButton->isVisible()) return;
    previewAllowMetadataSwitch = true;
    auto *item = tree->currentItem();
    if (item) selectVersion(item);
}

void CatalogDialog::retry()
{
    if (!catalog.ok() || tree->topLevelItemCount() == 0) {
        reloadCatalog();
        return;
    }
    if (auto *item = tree->currentItem()) selectVersion(item);
    else reloadCatalog();
}

void CatalogDialog::showPreviewLoading()
{
    previewTitle->setText(currentVersionId);
    previewMeta->setText(QStringLiteral("正在读取版本描述…"));
    previewJava->setText(QStringLiteral("Java 要求：读取中"));
    previewDownload->clear();
    previewUnknown->clear();
    previewUnknown->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:13px;"));
    previewDetails->clear();
    retryButton->hide();
    // 安装进行中切换预览：保留进度与「正在安装…」按钮，不让预览刷新盖掉安装反馈。
    if (!installing) {
        installButton->hide();
        installStatus->clear();
    }
    retryPreviewMetadataButton->hide();
    resetRecoveryUi();
}

void CatalogDialog::clearPreview()
{
    currentVersionId.clear();
    currentPreview = VersionPreview{};
    if (loaderChoice) {
        const QSignalBlocker block(loaderChoice);
        while (loaderChoice->count() > 1) loaderChoice->removeItem(1);
        loaderChoice->setCurrentIndex(0);
    }
    if (loaderStatus) loaderStatus->clear();
    ++optiFineRequest;
    optiFineCatalog = {};
    optiFineCatalogError.clear();
    optiFinePackageMessage.clear();
    optiFinePackageProblem.clear();
    optiFinePackageReady = false;
    if (optiFineChoice) {
        const QSignalBlocker block(optiFineChoice);
        while (optiFineChoice->count() > 1) optiFineChoice->removeItem(1);
        optiFineChoice->setCurrentIndex(0);
    }
    if (optiFinePackage) {
        optiFinePackage->clear();
        optiFinePackage->hide();
    }
    if (chooseOptiFineButton) chooseOptiFineButton->hide();
    if (optiFineStatus) {
        optiFineStatus->clear();
        optiFineStatus->setStyleSheet(QStringLiteral("color:#8fa5a4;font-size:12px;"));
    }
    if (installButton && !installing) {
        installButton->hide();
        installStatus->clear();
    }
    previewTitle->setText(QStringLiteral("选择一个版本"));
    previewMeta->setText(QStringLiteral("左侧列出官方清单中的全部版本；选择后显示安装预览。"));
    previewJava->clear();
    previewDownload->clear();
    previewUnknown->clear();
    previewUnknown->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:13px;"));
    previewDetails->clear();
    retryButton->hide();
    if (!installing) {
        installButton->hide();
        installStatus->clear();
    }
    retryPreviewMetadataButton->hide();
    resetRecoveryUi();
}

void CatalogDialog::showPreview(const VersionPreview &preview)
{
    previewTitle->setText(preview.id);
    CatalogVersion version;
    version.id = preview.id;
    version.type = preview.type;
    QStringList meta;
    meta << typeLabel(version);
    if (preview.id == catalog.latestRelease) meta << QStringLiteral("最新正式版");
    if (preview.id == catalog.latestSnapshot) meta << QStringLiteral("最新快照");
    if (preview.fromCache) meta << QStringLiteral("版本描述来自本地缓存");
    previewMeta->setText(meta.join(QStringLiteral(" · ")));

    previewJava->setText(
        preview.javaDeclared
            ? QStringLiteral("Java 要求：Java %1%2")
                  .arg(preview.javaMajor)
                  .arg(preview.javaComponent.isEmpty()
                           ? QString()
                           : QStringLiteral("（%1）").arg(preview.javaComponent))
            : QStringLiteral("Java 要求：版本描述未声明，需要可验证的兼容依据"));

    previewDownload->setText(
        QStringLiteral("%1 %2 · 可复用 %3")
            .arg(preview.unknownItems > 0 ? QStringLiteral("预计下载至少")
                                          : QStringLiteral("预计下载"),
                 sizeText(preview.downloadBytes), sizeText(preview.reusableBytes)));

    if (preview.unknown.isEmpty()) {
        previewUnknown->setText(QStringLiteral("未发现信息不足的项目。"));
        previewUnknown->setStyleSheet(QStringLiteral("color:#8cecc5;font-size:13px;"));
    } else {
        const auto unknownText = QStringLiteral("未知项 %1：%2")
                                     .arg(preview.unknown.size())
                                     .arg(preview.unknown.join(QStringLiteral("；")));
        previewUnknown->setText(unknownText);
        previewUnknown->setStyleSheet(QStringLiteral("color:#ffce90;font-size:13px;"));
    }
    if (!preview.loaderError.isEmpty()) {
        previewUnknown->setText(QStringLiteral("加载器不可用：%1").arg(preview.loaderError));
        previewUnknown->setStyleSheet(QStringLiteral("color:#ff9f9f;font-size:13px;"));
        loaderStatus->setText(QStringLiteral("无法安装所选加载器：%1").arg(preview.loaderError));
        loaderStatus->setStyleSheet(QStringLiteral("color:#ffce90;font-size:12px;"));
    }

    retryButton->hide();
    // 版本描述已加载但加载器元数据被锁定来源拦下时，保留仅为元数据换源的授权入口。
    retryPreviewMetadataButton->setVisible(preview.gated);
    resetRecoveryUi();
    currentPreview = preview;
    // 预览详情、OptiFine 依据与安装按钮状态由同一组共享判定刷新，保证清单与最终组件一致。
    refreshOptiFineUi();
}

// 确认清单：版本、来源、目标位置、预计下载量与可复用内容、Java 处理方式。
QString CatalogDialog::confirmationText(const CatalogVersion &version) const
{
    QStringList lines;
    lines << QStringLiteral("版本：%1（%2）").arg(version.id, typeLabel(version));
    lines << QStringLiteral("下载源：%1").arg(installConfig.source.name());
    lines << QStringLiteral("安装位置：%1")
                 .arg(QDir::toNativeSeparators(installConfig.gameRoot));
    if (!currentPreview.loaderFamily.isEmpty()) {
        lines << QStringLiteral("模组加载器：%1 %2（%3）")
                     .arg(currentPreview.loaderFamily, currentPreview.loaderBuild,
                          currentPreview.loaderFullId);
        lines << loaderPrerequisiteNote(currentPreview.loaderFamily, true);
    } else {
        lines << QStringLiteral("模组加载器：无（只安装原版）");
    }
    const auto optiFine = currentOptiFine();
    if (optiFine.enabled) {
        const auto *build = currentOptiFineBuild();
        const auto compat = currentOptiFineCompatibility();
        const auto loader = currentLoader();
        if (build) {
            const auto display = optiFineShortName(*build);
            if (loader.valid()
                && (loader.kind == LoaderKind::Forge || loader.kind == LoaderKind::NeoForge)) {
                lines << QStringLiteral("OptiFine：%1 %2 + OptiFine %3（%4；作为 %5 兼容模组"
                                        "放入实例 mods/）")
                             .arg(loaderKindName(loader.kind), loader.build, display,
                                  optiFineCompatibilityLabel(compat.status),
                                  loaderKindName(loader.kind));
            } else {
                lines << QStringLiteral("OptiFine：OptiFine %1（独立安装；%2）")
                             .arg(display, optiFineCompatibilityLabel(compat.status));
            }
            lines << QStringLiteral("OptiFine 核对依据：%1").arg(compat.reason);
            lines << QStringLiteral("OptiFine 安装包：%1")
                         .arg(!optiFine.packagePath.isEmpty()
                                  ? optiFine.packagePath
                                  : (optiFinePackageReady
                                         ? QStringLiteral("复用任务管理的缓存副本（%1）").arg(build->fileName)
                                         : QStringLiteral("待选择本地文件（%1，以所选文件为准）")
                                               .arg(build->fileName)));
            if (optiFine.packagePath.isEmpty() && !optiFinePackageReady)
                lines << QStringLiteral("取得方式：%1").arg(optiFineGuidanceText());
        }
    }
    lines << QStringLiteral("预计下载：%1 · 可复用 %2")
                 .arg(sizeText(currentPreview.downloadBytes),
                      sizeText(currentPreview.reusableBytes));
    if (currentPreview.loaderFamily == QStringLiteral("Forge")) {
        lines << QStringLiteral("内容：原版客户端、依赖库与原生库、资源索引与资源、日志配置；"
                                "Forge 官方安装器、patched 客户端与版本配置");
    } else if (currentPreview.loaderFamily.isEmpty()) {
        lines << QStringLiteral("内容：客户端、依赖库与原生库、资源索引与资源、日志配置");
    } else {
        lines << QStringLiteral("内容：原版客户端、依赖库与原生库、资源索引与资源、日志配置；"
                                "%1 依赖库与版本配置")
                     .arg(currentPreview.loaderFamily);
    }
    if (installConfig.source.locked()) {
        lines << QStringLiteral("锁定来源：只从%1取得文件；缺失文件会暂停，由你选择重试、"
                                "本地补件或仅为该文件临时换源")
                     .arg(downloadSourceName(installConfig.source.preferred));
    } else {
        lines << QStringLiteral("自动换源：某个文件超时、缺失或校验失败时，只为该文件改用另一来源");
    }
    if (currentPreview.javaDeclared) {
        const auto system = inspectJava(installConfig.systemJava);
        if (system.isValid() && javaSatisfies(system, currentPreview.javaMajor)) {
            lines << QStringLiteral("Java：复用本机 Java %1").arg(system.version);
        } else {
            lines << QStringLiteral("Java：需要 Java %1（%2），缺少时下载到启动器管理的目录")
                         .arg(currentPreview.javaMajor)
                         .arg(currentPreview.javaComponent.isEmpty()
                                  ? QStringLiteral("未声明组件")
                                  : currentPreview.javaComponent);
        }
    } else {
        lines << QStringLiteral("Java：版本描述未声明要求，安装后需要手动指定运行时");
    }
    lines << QString();
    lines << QStringLiteral("确认后开始下载、校验与安装；已校验通过的文件会被复用，"
                            "现有实例与存档不受影响。");
    return lines.join(QLatin1Char('\n'));
}

void CatalogDialog::setInstallStatus(const QString &message, bool attention)
{
    installStatus->setText(message);
    installStatus->setStyleSheet(
        attention ? QStringLiteral("color:#ffce9f;font-size:13px;")
                  : QStringLiteral("color:#8cecc5;font-size:13px;"));
}

QString CatalogDialog::progressText() const
{
    if (!installProgress) return QStringLiteral("正在准备安装…");
    QString text = installProgress->phase();
    if (text.isEmpty()) text = QStringLiteral("正在安装…");
    const auto progress = installProgress->progress();
    if (progress.total > 0) {
        text += QStringLiteral(" %1/%2 个文件").arg(progress.completed).arg(progress.total);
    }
    if (progress.completedBytes > 0) {
        text += QStringLiteral(" · 已取得 %1").arg(sizeText(progress.completedBytes));
    }
    // 显示实际来源，包括装到一半才换源的文件；换源数量单独列出。
    text += QStringLiteral(" · 来源：%1")
                .arg(downloadSourceSummary(progress.reused, progress.downloadedOfficial,
                                           progress.downloadedBmclapi, progress.switched,
                                           progress.local, progress.paused));
    if (progress.paused > 0)
        text += QStringLiteral(" · %1 个文件已暂停，等待你的选择").arg(progress.paused);
    if (!progress.currentSource.isEmpty())
        text += QStringLiteral(" · 最近：%1（%2）").arg(progress.current, progress.currentSource);
    return text;
}

void CatalogDialog::installSelected()
{
    if (installing || !currentPreview.loaded) return;
    if (!currentPreview.loaderError.isEmpty()) {
        setInstallStatus(currentPreview.loaderError, true);
        return;
    }
    // 上次安装因锁定来源缺项暂停：直接重试同一份清单，已校验文件会复用。
    if (hasLastRequest && installButton->text() == QStringLiteral("重试安装")) {
        retryInstall();
        return;
    }
    const CatalogVersion *version = nullptr;
    for (const auto &candidate : catalog.versions) {
        if (candidate.id == currentVersionId) {
            version = &candidate;
            break;
        }
    }
    if (!version) {
        setInstallStatus(QStringLiteral("请先选择一个版本"), true);
        return;
    }
    // OptiFine 兼容性/安装包在写入前先核对：冲突与依据不足不弹确认、不写文件。
    const auto optiFine = currentOptiFine();
    if (optiFine.enabled) {
        const auto compat = currentOptiFineCompatibility();
        if (!compat.installable()) {
            setInstallStatus(optiFineBlockText(compat), true);
            emit installStatusChanged(installStatus->text());
            return;
        }
        if (!optiFinePackageProblem.isEmpty()) {
            setInstallStatus(optiFinePackageProblem, true);
            emit installStatusChanged(installStatus->text());
            return;
        }
        const auto *build = currentOptiFineBuild();
        if (build && optiFine.packagePath.isEmpty() && !optiFinePackageReady) {
            // 无法自动取得：保留已确认的游戏、加载器与 OptiFine 版本，只等玩家选择本地安装包。
            setInstallStatus(optiFineGuidanceText(), true);
            emit installStatusChanged(installStatus->text());
            optiFinePackage->setFocus();
            return;
        }
    }
    const auto answer = QMessageBox::question(
        this, QStringLiteral("确认安装"),
        QStringLiteral("%1\n\n确认开始安装？").arg(confirmationText(*version)),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    if (answer != QMessageBox::Yes) {
        setInstallStatus(QStringLiteral("已取消安装，没有写入任何文件。"), false);
        return;
    }
    InstallRequest request;
    request.version = *version;
    request.cache = config.cache;
    request.fetch = config.fetch;
    request.download = installConfig.download;
    request.source = installConfig.source;
    request.gameRoot = installConfig.gameRoot;
    request.reuseRoot = config.reuseRoot;
    request.javaRoot = installConfig.javaRoot;
    request.systemJava = installConfig.systemJava;
    request.installJava = true;
    request.allowJavaDownload = true;
    request.loader = currentLoader();
    request.optifine = optiFine;
    request.forgeInstaller = installConfig.forgeInstaller;
    hasLastRequest = true;
    lastRequest = request;
    startInstall(request);
}

void CatalogDialog::startInstall(const InstallRequest &request)
{
    installing = true;
    installSummary.clear();
    installButton->setEnabled(false);
    installButton->setText(QStringLiteral("正在安装…"));
    // 安装是后台任务：版本列表保持可滚动、可选择，玩家可以继续改选其他版本看预览；
    // 只禁用安装按钮，已开始的安装仍按开始时的版本清单完成。
    resetRecoveryUi();
    const auto policy = request.source;
    setInstallStatus(
        policy.locked()
            ? QStringLiteral("正在准备安装…（锁定来源：%1；缺项会暂停）").arg(policy.name())
            : QStringLiteral("正在准备安装…（首选来源：%1，失败时按文件换源）")
                  .arg(downloadSourceName(policy.preferred)),
        false);
    emit installStatusChanged(installStatus->text());
    installProgress = std::make_shared<InstallProgressState>();
    installTimer->start();
    const quint64 requestId = ++installRequest;
    auto *watcher = new QFutureWatcher<InstallResult>(this);
    connect(watcher, &QFutureWatcher<InstallResult>::finished, this,
            [this, watcher, requestId] {
                watcher->deleteLater();
                if (requestId != installRequest) return;
                installResult = watcher->result();
                finishInstall();
            });
    watcher->setFuture(installVersion(request, installProgress));
}

void CatalogDialog::retryInstall()
{
    if (installing || !hasLastRequest) return;
    startInstall(lastRequest);
}

void CatalogDialog::resetRecoveryUi()
{
    if (!pausedFiles) return;
    pausedFiles->blockSignals(true);
    pausedFiles->clear();
    pausedFiles->hide();
    recoverLocalButton->hide();
    recoverOtherSourceButton->hide();
    recoverMetadataButton->hide();
    pausedFiles->blockSignals(false);
}

void CatalogDialog::populatePausedFiles()
{
    pausedFiles->blockSignals(true);
    pausedFiles->clear();
    for (const auto &file : installResult.fileOutcomes) {
        if (!file.paused) continue;
        pausedFiles->addItem(file.label, file.relativePath);
    }
    pausedFiles->setVisible(pausedFiles->count() > 0);
    recoverLocalButton->setVisible(pausedFiles->count() > 0);
    recoverOtherSourceButton->setVisible(pausedFiles->count() > 0);
    pausedFiles->blockSignals(false);
}

void CatalogDialog::recoverLocalFile()
{
    if (installing || !hasLastRequest || !pausedFiles->count()) return;
    const auto relative = pausedFiles->currentData().toString();
    if (relative.isEmpty()) return;
    const auto path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择与清单 SHA1 一致的本地补件"),
        QFileInfo(installConfig.gameRoot).absolutePath());
    if (path.isEmpty()) return;
    lastRequest.downloadOptions.recoveries[relative].localFile =
        QFileInfo(path).absoluteFilePath();
    startInstall(lastRequest);
}

void CatalogDialog::recoverOtherSource()
{
    if (installing || !hasLastRequest || !pausedFiles->count()) return;
    const auto relative = pausedFiles->currentData().toString();
    if (relative.isEmpty()) return;
    lastRequest.downloadOptions.recoveries[relative].allowOtherSource = true;
    startInstall(lastRequest);
}

void CatalogDialog::recoverMetadata()
{
    if (installing || !hasLastRequest) return;
    lastRequest.allowMetadataSourceSwitch = true;
    startInstall(lastRequest);
}

void CatalogDialog::pollInstallProgress()
{
    if (!installing) return;
    setInstallStatus(progressText(), false);
    emit installStatusChanged(installStatus->text());
}

void CatalogDialog::finishInstall()
{
    installing = false;
    installTimer->stop();
    installButton->setEnabled(true);
    if (!installResult.ok) {
        installButton->setText(QStringLiteral("重试安装"));
        resetRecoveryUi();
        const auto reason = installResult.error.isEmpty()
            ? QStringLiteral("安装未完成")
            : installResult.error;
        QString detail = reason;
        if (installResult.gated) {
            recoverMetadataButton->show();
            detail += QStringLiteral(" · 可重试，或仅为元数据改用其他来源（文件仍遵守锁定）");
        }
        if (installResult.paused > 0) {
            populatePausedFiles();
            recoverLocalButton->show();
            recoverOtherSourceButton->show();
            detail += QStringLiteral(" · 暂停的文件：%1。可为选中文件提供经 SHA1 校验的本地补件，"
                                     "或仅为它临时换源；其他文件仍遵守锁定。")
                          .arg(installResult.pausedFiles.join(QStringLiteral("，")));
        }
        if ((installResult.local > 0 || installResult.switched > 0 || installResult.paused > 0)
            && !installResult.sourceSummary.isEmpty()) {
            detail += QStringLiteral(" · 实际来源：%1").arg(installResult.sourceSummary);
        }
        // 失败原因下面直接给出可执行的操作：重试只补未完成项、已校验内容复用、
        // 原有实例与存档不受影响。锁定来源或补件的具体选择按上面已经出现的按钮处理。
        QStringList lines{detail};
        lines << installResult.recoveryActions;
        setInstallStatus(lines.join(QLatin1Char('\n')), true);
        QString next;
        for (const auto &action : installResult.recoveryActions) {
            if (!action.isEmpty()) {
                next = action;
                break;
            }
        }
        if (installResult.paused > 0 || installResult.gated) {
            emit installStatusChanged(QStringLiteral("安装未完成：%1").arg(detail));
        } else {
            emit installStatusChanged(QStringLiteral("安装失败：%1%2")
                                          .arg(detail,
                                               next.isEmpty() ? QString()
                                                              : QStringLiteral("；%1").arg(next)));
        }
        return;
    }
    installButton->setText(QStringLiteral("重新安装"));
    const auto origin = installResult.sourceModeKey == QStringLiteral("auto")
        ? QStringLiteral("首选 %1").arg(installResult.sourceName)
        : QStringLiteral("锁定 %1").arg(installResult.sourceModeName);
    installSummary = QStringLiteral("已安装 %1：%2 个文件，%3 · 来源：%4，实际 %5")
                         .arg(installResult.versionId)
                         .arg(installResult.files)
                         .arg(sizeText(installResult.bytes))
                         .arg(origin)
                         .arg(installResult.sourceSummary.isEmpty()
                                  ? installResult.sourceName
                                  : installResult.sourceSummary);
    if (installResult.local > 0)
        installSummary += QStringLiteral(" · 本地补件 %1 个").arg(installResult.local);
    if (installResult.switched > 0) {
        const auto shown = installResult.switchedFiles.mid(0, 3);
        installSummary += QStringLiteral(" · 换源：%1%2")
                              .arg(shown.join(QStringLiteral("，")),
                                   installResult.switchedFiles.size() > 3
                                       ? QStringLiteral("…")
                                       : QString());
    }
    if (installResult.loaderInstalled) {
        installSummary += QStringLiteral(" · %1 %2")
                              .arg(loaderKindName(installResult.loader.kind),
                                   installResult.loaderBuild.build);
    }
    if (installResult.optiFineInstalled) {
        installSummary += QStringLiteral(" · OptiFine %1（%2）")
                              .arg(installResult.optiFineBuild,
                                   installResult.optiFineStandalone
                                       ? QStringLiteral("独立安装")
                                       : installResult.loader.valid()
                                             ? QStringLiteral("%1 模组")
                                                   .arg(loaderKindName(installResult.loader.kind))
                                             : QStringLiteral("模组"));
    }
    if (installResult.recovered > 0)
        installSummary += QStringLiteral(" · %1").arg(installResult.recoverySummary());
    if (installResult.java.isValid()) {
        installSummary += QStringLiteral(" · Java %1（%2）")
                              .arg(installResult.java.version,
                                   installResult.javaDownloaded ? QStringLiteral("已下载")
                                                                : QStringLiteral("复用"));
    }
    setInstallStatus(installSummary, false);
    emit installStatusChanged(installSummary);
    emit installed(installResult.versionDirectory, installResult.java.executable);
}

void CatalogDialog::showPreviewFailure(const VersionPreview &preview)
{
    previewTitle->setText(currentVersionId);
    previewMeta->setText(QStringLiteral("版本描述读取失败"));
    previewJava->clear();
    previewDownload->clear();
    previewUnknown->setText(preview.error);
    previewUnknown->setStyleSheet(QStringLiteral("color:#ff9f9f;font-size:13px;"));
    previewDetails->clear();
    retryButton->show();
    // 保留暂停信息：玩家可以重试或仅为版本描述临时改用另一来源。
    currentPreview = preview;
    retryPreviewMetadataButton->setVisible(preview.gated);
    if (!installing) {
        installButton->hide();
        installStatus->clear();
    }
    resetRecoveryUi();
}

void CatalogDialog::setStatus(const QString &message, bool attention)
{
    status->setText(message);
    status->setStyleSheet(attention ? QStringLiteral("color:#ffce90;font-size:13px;")
                                    : QStringLiteral("color:#a9bdbb;font-size:13px;"));
}
