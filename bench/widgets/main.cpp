#include "home.h"

#include "catalog.h"
#include "catalogdialog.h"
#include "download.h"
#include "java.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QTreeWidget>
#include <cstdio>

// 工单 30：Qt Widgets 候选的基准驱动。界面不是仿制品：这里实例化维护中的
// Home 与 CatalogDialog，只额外注入本地夹具、读取真实控件位置/状态并打印，
// 让 XTest 点击与滚轮能像用户一样驱动真实控件。--measure-startup / --measure-restore
// 与生产 main.cpp 使用同一测量点（首帧 Paint + 下一轮事件处理）。

namespace {

class StartupMeasure : public QObject {
public:
    QElapsedTimer timer;
    bool quitOnPaint = true;

    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Paint) {
            object->removeEventFilter(this);
            std::printf("%s first interactive paint: %.2f ms\n",
                        qPrintable(QGuiApplication::platformName()),
                        timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
            if (quitOnPaint) QTimer::singleShot(0, this, [] { QCoreApplication::quit(); });
        }
        return false;
    }
};

QString optionValue(const QStringList &args, const QString &name)
{
    const int index = args.indexOf(name);
    if (index < 0 || index + 1 >= args.size()) return {};
    return args.at(index + 1);
}

QByteArray compactJson(const QVariantMap &map)
{
    return QJsonDocument(QJsonObject::fromVariantMap(map)).toJson(QJsonDocument::Compact);
}

QVariantList globalRect(QWidget *widget)
{
    if (!widget || !widget->isVisible()) return {};
    const QPoint topLeft = widget->mapToGlobal(QPoint(0, 0));
    return {topLeft.x(), topLeft.y(), widget->width(), widget->height()};
}

QVariantList unionRect(const QList<QWidget *> &widgets)
{
    QRect united;
    for (auto *widget : widgets) {
        if (!widget || !widget->isVisible()) continue;
        const QPoint topLeft = widget->mapToGlobal(QPoint(0, 0));
        united = united.united(QRect(topLeft, widget->size()));
    }
    if (united.isEmpty()) return {};
    return {united.x(), united.y(), united.width(), united.height()};
}

QVariantList centerPoint(QWidget *widget)
{
    if (!widget || !widget->isVisible()) return {};
    const QPoint center = widget->mapToGlobal(widget->rect().center());
    return {center.x(), center.y()};
}

QLineEdit *fieldByAccessibleName(QWidget &window, const QString &name)
{
    for (auto *candidate : window.findChildren<QLineEdit *>()) {
        if (candidate->accessibleName() == name) return candidate;
    }
    return nullptr;
}

QMessageBox *visibleMessageBox()
{
    for (auto *widget : QApplication::topLevelWidgets()) {
        if (auto *box = qobject_cast<QMessageBox *>(widget)) {
            if (box->isVisible()) return box;
        }
    }
    return nullptr;
}

QVariantMap benchTargets(Home &home, CatalogDialog *dialog, QMessageBox *box)
{
    QVariantMap targets;
    targets[QStringLiteral("homeWindow")] = globalRect(&home);

    auto addButton = [&targets, &home](const QString &role, const char *objectName) {
        auto *button = home.findChild<QPushButton *>(objectName);
        const auto point = centerPoint(button);
        if (!point.isEmpty()) targets[role] = point;
    };
    auto addWidget = [&targets](const QString &role, QWidget *widget) {
        const auto rect = globalRect(widget);
        if (!rect.isEmpty()) targets[role] = rect;
    };
    addButton(QStringLiteral("openCatalog"), "install-game");
    addButton(QStringLiteral("browseVersions"), "browseVersions");
    addWidget(QStringLiteral("instanceRegion"), home.findChild<QWidget *>("instance"));
    addWidget(QStringLiteral("accountCombo"), home.findChild<QWidget *>("account"));
    addWidget(QStringLiteral("windowCombo"), home.findChild<QWidget *>("windowPreference"));
    addWidget(QStringLiteral("titleRegion"), home.findChild<QWidget *>("title"));
    addButton(QStringLiteral("checkButton"), "check");
    addButton(QStringLiteral("launchButton"), "launch");
    addWidget(QStringLiteral("gameField"), fieldByAccessibleName(home, QStringLiteral("游戏目录")));
    addWidget(QStringLiteral("javaField"), fieldByAccessibleName(home, QStringLiteral("Java 运行时")));
    addWidget(QStringLiteral("playerField"), fieldByAccessibleName(home, QStringLiteral("离线玩家名")));

    if (dialog && dialog->isVisible()) {
        targets[QStringLiteral("catalogWindow")] = globalRect(dialog);
        auto *tree = dialog->findChild<QTreeWidget *>("versionTree");
        if (tree) {
            addWidget(QStringLiteral("listRegion"), tree->viewport());
            if (auto *first = tree->topLevelItem(0)) {
                const QRect row = tree->visualItemRect(first);
                if (!row.isEmpty()) {
                    const QPoint center =
                        tree->viewport()->mapToGlobal(row.center());
                    targets[QStringLiteral("versionRow")] = QVariantList{center.x(), center.y()};
                }
            }
        }
        const auto preview = unionRect(
            {dialog->findChild<QWidget *>("previewTitle"),
             dialog->findChild<QWidget *>("previewMeta"),
             dialog->findChild<QWidget *>("previewDownload")});
        if (!preview.isEmpty()) targets[QStringLiteral("previewRegion")] = preview;
        auto *install = dialog->findChild<QPushButton *>("installVersion");
        const auto installPoint = centerPoint(install);
        if (!installPoint.isEmpty()) targets[QStringLiteral("installButton")] = installPoint;
    }
    if (box) {
        targets[QStringLiteral("confirmWindow")] = globalRect(box);
        auto *yes = box->button(QMessageBox::Yes);
        auto *no = box->button(QMessageBox::No);
        if (yes) {
            const QPoint center = yes->mapToGlobal(yes->rect().center());
            targets[QStringLiteral("confirmInstall")] = QVariantList{center.x(), center.y()};
        }
        if (no) {
            const QPoint center = no->mapToGlobal(no->rect().center());
            targets[QStringLiteral("cancelInstall")] = QVariantList{center.x(), center.y()};
        }
    }
    return targets;
}

QVariantMap benchState(Home &home, CatalogDialog *dialog, QMessageBox *box)
{
    QVariantMap state;
    auto labelText = [&home](const char *name) {
        auto *label = home.findChild<QLabel *>(name);
        return label ? label->text() : QString();
    };
    auto *instance = home.findChild<QComboBox *>("instance");
    auto *account = home.findChild<QComboBox *>("account");
    auto *windowCombo = home.findChild<QComboBox *>("windowPreference");
    auto *launch = home.findChild<QPushButton *>("launch");
    auto *game = fieldByAccessibleName(home, QStringLiteral("游戏目录"));
    auto *java = fieldByAccessibleName(home, QStringLiteral("Java 运行时"));
    auto *player = fieldByAccessibleName(home, QStringLiteral("离线玩家名"));
    state[QStringLiteral("badge")] = labelText("badge");
    state[QStringLiteral("title")] = labelText("title");
    state[QStringLiteral("hint")] = labelText("hint");
    state[QStringLiteral("gamePath")] = game ? game->text() : QString();
    state[QStringLiteral("javaPath")] = java ? java->text() : QString();
    state[QStringLiteral("playerName")] = player ? player->text() : QString();
    state[QStringLiteral("selectedInstance")] =
        instance ? instance->currentData().toString() : QString();
    state[QStringLiteral("instanceCount")] = instance ? instance->count() : 0;
    state[QStringLiteral("selectedAccount")] =
        account ? account->currentData().toString() : QString();
    state[QStringLiteral("accountCount")] = account ? account->count() : 0;
    state[QStringLiteral("windowPreference")] =
        windowCombo ? windowCombo->currentData().toInt() : 0;
    state[QStringLiteral("launchEnabled")] = launch ? launch->isEnabled() : false;
    state[QStringLiteral("catalogOpen")] = dialog && dialog->isVisible();
    auto *tree = dialog ? dialog->findChild<QTreeWidget *>("versionTree") : nullptr;
    state[QStringLiteral("catalogCount")] = tree ? tree->topLevelItemCount() : 0;
    auto *catalogStatus = dialog ? dialog->findChild<QLabel *>("catalogStatus") : nullptr;
    state[QStringLiteral("catalogStatus")] =
        catalogStatus ? catalogStatus->text() : QString();
    state[QStringLiteral("selectedVersion")] =
        (tree && tree->currentItem()) ? tree->currentItem()->data(0, Qt::UserRole).toString()
                                      : QString();
    auto *install = dialog ? dialog->findChild<QPushButton *>("installVersion") : nullptr;
    state[QStringLiteral("installEnabled")] =
        install && install->isVisible() && install->isEnabled();
    state[QStringLiteral("previewLoaded")] = install && install->isVisible();
    state[QStringLiteral("installing")] =
        install && install->text().contains(QStringLiteral("正在安装"));
    state[QStringLiteral("confirmVisible")] = box != nullptr;
    auto *installStatus = dialog ? dialog->findChild<QLabel *>("installStatus") : nullptr;
    state[QStringLiteral("installStatus")] =
        installStatus ? installStatus->text() : QString();
    return state;
}

} // namespace

int main(int argc, char **argv)
{
    QElapsedTimer timer;
    timer.start();
#ifdef Q_OS_LINUX
    const bool useGenericTheme = !qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")
        && qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':').contains("KDE");
    if (useGenericTheme) qputenv("QT_QPA_PLATFORMTHEME", "generic");
#endif
    QApplication app(argc, argv);
#ifdef Q_OS_LINUX
    if (useGenericTheme) qunsetenv("QT_QPA_PLATFORMTHEME");
#endif
    app.setApplicationName("Local Launcher");
    app.setWindowIcon(QIcon(":/mountain.svg"));

    const bool measureStartup = app.arguments().contains("--measure-startup");
    const bool measureRestore = app.arguments().contains("--measure-restore");
    const bool benchCoords = app.arguments().contains("--bench-coords");
    const QString fixture = optionValue(app.arguments(), QStringLiteral("--fixture"));

    CatalogFetch fetch = httpFetch();
    if (!fixture.isEmpty()) {
        fetch = [fixture](const QUrl &url, QByteArray *body, QString *error) {
            QUrl target = url;
            if (url.toString()
                == QStringLiteral("https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"))
                target = QUrl(fixture + QStringLiteral("/version_manifest_v2.json"));
            return httpFetch()(target, body, error);
        };
    }

    // 基准夹具的下载接缝：资产对象在安装代码中固定使用官方 resources 主机，
    // 注入的 DownloadFetch 只把该主机的 URL 改写到本地夹具，其余与生产相同。
    DownloadFetch downloadFetch = httpDownloadFetch();
    if (!fixture.isEmpty()) {
        downloadFetch = [fixture](const QUrl &url, const DownloadResume &resume,
                                  DownloadResponse *response, QString *error) {
            QUrl target = url;
            if (url.host().compare(QStringLiteral("resources.download.minecraft.net"),
                                   Qt::CaseInsensitive) == 0)
                target = QUrl(fixture + QStringLiteral("/assets") + url.path());
            return httpDownloadFetch()(target, resume, response, error);
        };
    }
    const auto policy = DownloadSourcePolicy::automatic(DownloadSource::Official);
    Home window;
    window.setCatalogSetup({fetch, CatalogCache::defaults(),
                            qEnvironmentVariable("BENCH_REUSE_ROOT"), policy});
    window.setInstallSetup({fetch, downloadFetch, policy,
                            qEnvironmentVariable("BENCH_GAME_ROOT", defaultGameRoot()),
                            qEnvironmentVariable("BENCH_JAVA_ROOT", defaultJavaRoot()),
                            qEnvironmentVariable("BENCH_SYSTEM_JAVA",
                                                 QStandardPaths::findExecutable(QStringLiteral("java")))});
    window.setWindowIntentHandler([&app, &window](WindowIntent intent) {
        switch (intent) {
        case WindowIntent::Keep:
            break;
        case WindowIntent::Hide:
            window.hide();
            break;
        case WindowIntent::Restore:
            window.show();
            window.raise();
            window.activateWindow();
            break;
        case WindowIntent::Quit:
            app.quit();
            break;
        }
    });

    StartupMeasure measure;
    measure.timer = timer;
    if (measureStartup || measureRestore) {
        measure.quitOnPaint = measureStartup;
        window.installEventFilter(&measure);
    }
    if (measureRestore) {
        window.setReportHandler([&measure](const Readiness &report) {
            std::printf("restore report: ready=%d version=%s java=%s issues=%lld at %.2f ms\n",
                        report.ready() ? 1 : 0, qPrintable(report.version),
                        qPrintable(report.javaVersion),
                        static_cast<long long>(report.issues.size()),
                        measure.timer.nsecsElapsed() / 1e6);
            std::fflush(stdout);
        });
    }

    if (benchCoords) {
        QPointer<CatalogDialog> catalogDialog;
        auto *printTimer = new QTimer(&app);
        printTimer->setInterval(80);
        QObject::connect(printTimer, &QTimer::timeout, &app, [&window, &catalogDialog] {
            auto *dialog = window.findChild<CatalogDialog *>("catalogDialog");
            if (dialog && dialog->isVisible() && !catalogDialog) {
                // 基准里两个窗口都在 (0,0)，由 harness 用 XRaiseWindow 决定谁在前
                //（真实桌面由窗口管理器完成），以适配 Xvfb 指针范围 1280x1024。
                dialog->move(0, 0);
                catalogDialog = dialog;
            }
            if (catalogDialog && !catalogDialog->isVisible()) catalogDialog = nullptr;
            auto *box = visibleMessageBox();
            static QByteArray lastTargets;
            static QByteArray lastState;
            const auto targets = compactJson(benchTargets(window, dialog, box));
            if (targets != lastTargets) {
                lastTargets = targets;
                std::printf("BENCH_TARGETS %s\n", targets.constData());
                std::fflush(stdout);
            }
            const auto state = compactJson(benchState(window, dialog, box));
            if (state != lastState) {
                lastState = state;
                std::printf("BENCH_STATE %s\n", state.constData());
                std::fflush(stdout);
            }
        });
        printTimer->start();
    }

    window.show();
    return app.exec();
}
