#include "home.h"
#include "theme.h"

#include "catalogdialog.h"
#include "diagnostics.h"
#include "import.h"
#include "moddialog.h"
#include "optifineinstall.h"

#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QFont>
#include <QFrame>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QShowEvent>
#include <QStandardPaths>
#include <QSaveFile>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace {
class Landscape : public QWidget {
    const QPixmap image{":/valley.png"};

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath clip;
        clip.addRoundedRect(rect(), 16, 16);
        painter.setClipPath(clip);
        painter.drawPixmap(rect(), image);
    }
};

QString badgeStyle(kde_theme::SemanticColor role)
{
    return kde_theme::semanticTextStyle(
        role,
        QStringLiteral("background:%1;border-radius:6px;font-size:12px;padding:4px 10px;")
            .arg(QGuiApplication::palette().color(QPalette::AlternateBase).name()));
}

QLabel *text(const QString &content, const QString &style)
{
    auto *label = new QLabel(content);
    label->setTextFormat(Qt::PlainText);
    label->setStyleSheet(style);
    return label;
}

QLabel *icon(const char *path, int size)
{
    auto *label = new QLabel;
    label->setFixedSize(size, size);
    label->setPixmap(QIcon(path).pixmap(size, size));
    return label;
}

QLineEdit *pathField(QVBoxLayout *layout, const char *art, const QString &caption,
                     const QString &placeholder, QPushButton *browse, QWidget *prefix = nullptr)
{
    auto *label = text(caption, kde_theme::paletteTextStyle(QPalette::WindowText, "font-size:15px;font-weight:600;"));
    auto *head = new QHBoxLayout;
    head->setSpacing(9);
    head->addWidget(icon(art, 20));
    head->addWidget(label);
    layout->addLayout(head);
    layout->addSpacing(10);

    auto *field = new QLineEdit;
    field->setPlaceholderText(placeholder);
    field->setAccessibleName(caption);
    field->setMinimumHeight(44);
    field->setClearButtonEnabled(true);
    label->setBuddy(field);
    if (browse) browse->setMinimumSize(112, 44);
    auto *row = new QHBoxLayout;
    row->setSpacing(12);
    if (prefix) row->addWidget(prefix);
    row->addWidget(field, 1);
    if (browse) row->addWidget(browse);
    layout->addLayout(row);
    return field;
}

// 启动失败时的恢复建议：按原因给出可行的下一步，不猜测日志里没有的内容。
QString recoverySuggestion(const QString &reason)
{
    if (reason.contains(QStringLiteral("提前退出")) || reason.contains(QStringLiteral("异常结束")))
        return QStringLiteral("查看日志里的错误行，确认游戏版本与 Java 运行时匹配后重试。");
    if (reason.contains(QStringLiteral("缺失")) || reason.contains(QStringLiteral("找不到")))
        return QStringLiteral("核对游戏目录和 Java 运行时路径，补齐缺少的文件后重新检查。");
    if (reason.contains(QStringLiteral("无法启动 Java")))
        return QStringLiteral("确认 Java 可执行文件仍然存在并且可以运行，然后重试。");
    if (reason.contains(QStringLiteral("继承版本")))
        return QStringLiteral("改选独立的原版实例后再启动。");
    return QStringLiteral("核对游戏目录、Java 运行时和日志后重试。");
}

// 兼容选择的展示行：说明每个可用运行时的实际版本、架构与路径。
QStringList javaChoiceLines(const QVector<JavaRuntime> &choices)
{
    if (choices.isEmpty()) {
        return {QStringLiteral("可用选择：没有找到兼容的 Java 运行时。"
                               "请先准备匹配游戏版本与本机架构的运行时，填入「Java 运行时」后"
                               "点「指定此 Java」。")};
    }
    QStringList lines{QStringLiteral("可用选择（在「Java 运行时」中选择后点「指定此 Java」）：")};
    for (const auto &choice : choices) {
        lines << QStringLiteral("· %1 — %2").arg(describeJavaRuntime(choice),
                                                   QDir::toNativeSeparators(choice.executable));
    }
    return lines;
}
}

Home::Home()
{
    setObjectName("home");
    setWindowTitle(QStringLiteral("本地游戏 · 启动前检查"));
    resize(898, 606);
    setMinimumWidth(680);
    // checkLocalGame 另有「注入平台能力」的重载（工单 19）：这里显式选默认探测本机
    // 环境的重载，界面测试仍可整体替换这个接缝。
    readinessCheck = [](const QString &gamePath, const QString &javaPath) {
        return checkLocalGame(gamePath, javaPath);
    };
    setStyleSheet(kde_theme::paletteStyleSheet(palette()));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(34, 24, 34, 26);
    layout->setSpacing(0);
    auto *head = new QHBoxLayout;
    head->setSpacing(11);
    head->addWidget(icon(":/mountain.svg", 34));
    head->addWidget(text("本地游戏", kde_theme::paletteTextStyle(QPalette::WindowText, " font-size:20px; font-weight:650;")));
    head->addSpacing(4);
    head->addWidget(text("Minecraft Java 版", kde_theme::paletteTextStyle(QPalette::Mid, QStringLiteral(" border-left:1px solid %1; padding-left:15px; font-size:14px;").arg(palette().color(QPalette::Mid).name()))));
    head->addStretch();
    head->addWidget(icon(":/shield.svg", 17));
    head->addWidget(text("离线只读", kde_theme::paletteTextStyle(QPalette::Mid, " font-size:13px;")));
    head->addSpacing(14);
    installGame = new QPushButton("安装");
    installGame->setObjectName("install-game");
    installGame->setMinimumSize(88, 34);
    installGame->setCursor(Qt::PointingHandCursor);
    installGame->setToolTip("从官方源安装原版游戏到启动器管理的目录，并显示进度与实际来源");
    head->addWidget(installGame);
    head->addSpacing(8);
    browseCatalog = new QPushButton("浏览版本");
    browseCatalog->setObjectName("browseVersions");
    browseCatalog->setMinimumSize(104, 34);
    browseCatalog->setCursor(Qt::PointingHandCursor);
    browseCatalog->setToolTip("浏览官方版本清单并预览安装内容");
    head->addWidget(browseCatalog);
    layout->addLayout(head);
    layout->addSpacing(22);

    auto *banner = new Landscape;
    banner->setMinimumHeight(160);
    banner->setMaximumHeight(236);
    auto *intro = new QVBoxLayout(banner);
    intro->setContentsMargins(30, 18, 24, 18);
    intro->setSpacing(0);
    badge = text({}, "");
    badge->setObjectName("badge");
    title = text({}, kde_theme::paletteTextStyle(QPalette::WindowText, " font-size:30px; font-weight:700;"));
    title->setObjectName("title");
    description = text({}, kde_theme::paletteTextStyle(QPalette::WindowText, " font-size:14px;"));
    description->setObjectName("description");
    intro->addStretch();
    intro->addWidget(badge, 0, Qt::AlignLeft);
    intro->addSpacing(10);
    intro->addWidget(title);
    intro->addSpacing(6);
    intro->addWidget(description);
    intro->addStretch();
    layout->addWidget(banner, 1);
    layout->addSpacing(24);

    browseGame = new QPushButton("选择目录");
    game = pathField(layout, ":/folder.svg", "游戏目录", "选择游戏根目录或 versions 下的版本文件夹", browseGame);
    layout->addSpacing(19);
    browseJava = new QPushButton("选择 Java");
    java = pathField(layout, ":/java.svg", "Java 运行时", "选择 Java 可执行文件或输入 Java 安装目录", browseJava);
    java->setText(QDir::toNativeSeparators(QStandardPaths::findExecutable("java")));
    layout->addSpacing(19);
    account = new QComboBox;
    account->setObjectName("account");
    account->setAccessibleName("已保存账号");
    account->setPlaceholderText("已保存账号");
    account->setMinimumSize(184, 44);
    account->setToolTip("本机保存的离线账号");
    saveAccount = new QPushButton("保存账号");
    saveAccount->setObjectName("save-account");
    saveAccount->setMinimumSize(112, 44);
    player = pathField(layout, ":/inspect.svg", "离线玩家名", "用于设置本地玩家名", saveAccount, account);
    layout->addSpacing(10);
    microsoftSignIn = new QPushButton("登录微软账号");
    microsoftSignIn->setObjectName("microsoft-sign-in");
    microsoftSignIn->setMinimumHeight(44);
    microsoftSignIn->setToolTip("浏览器登录：授权码 + PKCE，经系统浏览器完成微软官方登录");
    microsoftDeviceSignIn = new QPushButton("设备码登录");
    microsoftDeviceSignIn->setObjectName("microsoft-device-sign-in");
    microsoftDeviceSignIn->setMinimumHeight(44);
    microsoftDeviceSignIn->setToolTip("设备码登录：在另一台设备或浏览器输入微软显示的代码完成登录");
    signOutMicrosoft = new QPushButton("退出登录");
    signOutMicrosoft->setObjectName("microsoft-sign-out");
    signOutMicrosoft->setMinimumHeight(44);
    signOutMicrosoft->setToolTip("删除当前微软账号在本机保存的登录凭据");
    signOutMicrosoft->hide();
    auto *microsoftRow = new QHBoxLayout;
    microsoftRow->setSpacing(12);
    microsoftRow->addStretch(1);
    microsoftRow->addWidget(signOutMicrosoft);
    microsoftRow->addWidget(microsoftDeviceSignIn);
    microsoftRow->addWidget(microsoftSignIn);
    layout->addLayout(microsoftRow);

    // 设备码登录面板：完整显示一次性代码、复制/打开验证页与倒计时。
    deviceCodePanel = new QFrame;
    deviceCodePanel->setObjectName("device-code-panel");
    deviceCodePanel->setFrameShape(QFrame::StyledPanel);
    deviceCodePanel->hide();
    auto *deviceLayout = new QVBoxLayout(deviceCodePanel);
    deviceLayout->setContentsMargins(14, 12, 14, 12);
    deviceLayout->setSpacing(8);
    deviceLayout->addWidget(text(QStringLiteral("设备码登录：请在系统浏览器打开验证页面并输入下方代码"),
                                 kde_theme::paletteTextStyle(QPalette::WindowText, "font-size:13px;")));
    deviceCodeValue = new QLabel;
    deviceCodeValue->setObjectName("device-code");
    QFont codeFont = deviceCodeValue->font();
    codeFont.setFamilies({QStringLiteral("monospace")});
    codeFont.setPointSize(20);
    codeFont.setBold(true);
    deviceCodeValue->setFont(codeFont);
    deviceCodeValue->setTextInteractionFlags(Qt::TextSelectableByMouse);
    deviceCodeValue->setAlignment(Qt::AlignCenter);
    deviceLayout->addWidget(deviceCodeValue);
    auto *deviceActions = new QHBoxLayout;
    deviceActions->setSpacing(8);
    copyDeviceCodeButton = new QPushButton(QStringLiteral("复制代码"));
    copyDeviceCodeButton->setObjectName("copy-device-code");
    openDeviceUriButton = new QPushButton(QStringLiteral("打开验证页面"));
    openDeviceUriButton->setObjectName("open-device-uri");
    deviceCodeCountdown = new QLabel;
    deviceCodeCountdown->setObjectName("device-code-countdown");
    deviceActions->addWidget(copyDeviceCodeButton);
    deviceActions->addWidget(openDeviceUriButton);
    deviceActions->addStretch(1);
    deviceActions->addWidget(deviceCodeCountdown);
    deviceLayout->addLayout(deviceActions);
    layout->addWidget(deviceCodePanel);
    deviceCodeTimer = new QTimer(this);
    deviceCodeTimer->setInterval(1000);
    layout->addSpacing(19);
    auto *instanceCaption = text("游戏实例", kde_theme::paletteTextStyle(QPalette::WindowText, "font-size:15px;font-weight:600;"));
    auto *instanceHead = new QHBoxLayout;
    instanceHead->setSpacing(9);
    instanceHead->addWidget(icon(":/folder.svg", 20));
    instanceHead->addWidget(instanceCaption);
    layout->addLayout(instanceHead);
    layout->addSpacing(10);
    instance = new QComboBox;
    instance->setObjectName("instance");
    instance->setAccessibleName("游戏实例");
    instance->setPlaceholderText("尚未创建实例");
    instance->setMinimumHeight(44);
    instance->setToolTip("同一游戏版本的不同实例各有存档、模组和配置");
    instanceCaption->setBuddy(instance);
    newInstance = new QPushButton("新建实例");
    newInstance->setObjectName("new-instance");
    newInstance->setMinimumSize(104, 44);
    importInstanceButton = new QPushButton("导入实例");
    importInstanceButton->setObjectName("import-instance");
    importInstanceButton->setMinimumSize(104, 44);
    importInstanceButton->setToolTip("从版本文件夹或已有游戏目录复制选定的存档、模组和配置");
    addModsButton = new QPushButton("添加模组");
    addModsButton->setObjectName("add-mods");
    addModsButton->setMinimumSize(104, 44);
    addModsButton->setToolTip("向所选实例添加模组，并预览/补齐 Fabric API 等必要的前置库");
    deleteInstance = new QPushButton("删除实例");
    deleteInstance->setObjectName("delete-instance");
    deleteInstance->setMinimumSize(104, 44);
    auto *instanceRow = new QHBoxLayout;
    instanceRow->setSpacing(12);
    instanceRow->addWidget(instance, 1);
    instanceRow->addWidget(newInstance);
    instanceRow->addWidget(importInstanceButton);
    instanceRow->addWidget(addModsButton);
    instanceRow->addWidget(deleteInstance);
    layout->addLayout(instanceRow);
    layout->addSpacing(10);
    // 实例级 Java：手动选择的运行时经校验后只指定给所选实例，界面显示实际生效的
    // 版本与架构；指定的运行时不可用时在这里和启动前说明原因并给出兼容选择。
    instanceJava = text({}, kde_theme::paletteTextStyle(QPalette::Mid, " font-size:13px;"));
    instanceJava->setObjectName("instanceJava");
    instanceJava->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    instanceJava->setWordWrap(true);
    followCheck = new QPushButton("跟随检查");
    followCheck->setObjectName("clear-java");
    followCheck->setMinimumSize(104, 38);
    followCheck->setToolTip("取消对所选实例的 Java 指定，改用本轮检查的 Java");
    assignJava = new QPushButton("指定此 Java");
    assignJava->setObjectName("assign-java");
    assignJava->setMinimumSize(112, 38);
    assignJava->setToolTip("把上方「Java 运行时」指定给所选实例；只影响这个实例，"
                           "不会改动其他实例或系统默认 Java");
    auto *instanceJavaRow = new QHBoxLayout;
    instanceJavaRow->setSpacing(12);
    instanceJavaRow->addWidget(instanceJava, 1);
    instanceJavaRow->addWidget(followCheck);
    instanceJavaRow->addWidget(assignJava);
    layout->addLayout(instanceJavaRow);
    layout->addSpacing(19);
    auto *windowHead = new QHBoxLayout;
    windowHead->setSpacing(9);
    windowHead->addWidget(icon(":/shield.svg", 20));
    windowHead->addWidget(text("窗口行为", kde_theme::paletteTextStyle(QPalette::WindowText, "font-size:15px;font-weight:600;")));
    layout->addLayout(windowHead);
    layout->addSpacing(10);
    windowPreference = new QComboBox;
    windowPreference->setObjectName("windowPreference");
    windowPreference->setAccessibleName("窗口行为");
    windowPreference->setMinimumHeight(44);
    windowPreference->addItem("保持原样（默认）", int(WindowPreference::Keep));
    windowPreference->addItem("成功后隐藏，游戏结束后恢复", int(WindowPreference::HideUntilExit));
    windowPreference->addItem("成功后完全退出启动器", int(WindowPreference::QuitOnSuccess));
    windowPreference->setToolTip("只在游戏已开始运行后生效；启动失败时始终保留窗口");
    windowPreference->setCurrentIndex(
        qMax(0, windowPreference->findData(int(windowSettings.preference()))));
    layout->addWidget(windowPreference);
    layout->addSpacing(19);
    auto *sourceHead = new QHBoxLayout;
    sourceHead->setSpacing(9);
    sourceHead->addWidget(icon(":/shield.svg", 20));
    sourceHead->addWidget(text("下载源", kde_theme::paletteTextStyle(QPalette::WindowText, "font-size:15px;font-weight:600;")));
    layout->addLayout(sourceHead);
    layout->addSpacing(10);
    sourceMode = new QComboBox;
    sourceMode->setObjectName("sourceMode");
    sourceMode->setAccessibleName("下载源");
    sourceMode->setMinimumHeight(44);
    sourceMode->setToolTip("自动换源，或锁定只从官方源/BMCLAPI 取得文件；选择会保存并沿用");
    layout->addWidget(sourceMode);
    populateSourceModes();
    windowPolicy.setPreference(windowSettings.preference());
    windowPolicy.setIntentHandler([this](WindowIntent intent) { handleWindowIntent(intent); });
    // 登录/刷新/启动准备等后台任务使用自有受管线程池，退出时由 cancelBackgroundWorkAndWait
    // 做 clear() + 有界等待，不占用全局 QThreadPool。
    taskPool = new QThreadPool;
    taskPool->setMaxThreadCount(4);
    layout->addSpacing(26);
    auto *rule = new QWidget;
    rule->setFixedHeight(1);
    rule->setStyleSheet(QStringLiteral("background:%1;").arg(palette().color(QPalette::Mid).name()));
    layout->addWidget(rule);
    layout->addSpacing(20);
    auto *footer = new QHBoxLayout;
    footer->setSpacing(12);
    hint = text({}, kde_theme::paletteTextStyle(QPalette::Mid, " font-size:13px;"));
    hint->setObjectName("hint");
    hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    hint->setWordWrap(true);
    copyReport = new QPushButton("复制诊断");
    copyReport->setObjectName("copy-diagnostics");
    copyReport->setMinimumSize(96, 38);
    copyReport->setToolTip("复制已脱敏的启动诊断");
    copyReport->hide();
    details = new QPushButton("查看详情");
    details->setObjectName("details");
    details->setMinimumSize(76, 38);
    rerunOnboarding = new QPushButton("重新引导");
    rerunOnboarding->setObjectName("rerun-onboarding");
    rerunOnboarding->setMinimumSize(76, 38);
    rerunOnboarding->setToolTip("重新打开首次运行引导，调整 Java、外观、下载源与代理或登录账号");
    check = new QPushButton;
    check->setObjectName("check");
    check->setMinimumSize(154, 46);
    check->setIconSize({20, 20});
    launch = new QPushButton("启动游戏");
    launch->setObjectName("launch");
    launch->setMinimumSize(132, 46);
    footer->addWidget(hint, 1);
    footer->addWidget(copyReport);
    footer->addWidget(details);
    footer->addWidget(rerunOnboarding);
    footer->addWidget(check);
    footer->addWidget(launch);
    layout->addLayout(footer);

    connect(installGame, &QPushButton::clicked, this, &Home::openCatalog);
    for (auto *button : {browseGame, browseJava, check, details, launch, saveAccount, copyReport,
                         newInstance, importInstanceButton, deleteInstance, installGame,
                         microsoftSignIn, signOutMicrosoft, rerunOnboarding, assignJava,
                         microsoftDeviceSignIn, copyDeviceCodeButton, openDeviceUriButton,
                         followCheck, addModsButton})
        button->setCursor(Qt::PointingHandCursor);
    connect(browseGame, &QPushButton::clicked, this, &Home::selectGame);
    connect(browseJava, &QPushButton::clicked, this, &Home::selectJava);
    connect(browseCatalog, &QPushButton::clicked, this, &Home::openCatalog);
    connect(saveAccount, &QPushButton::clicked, this, &Home::savePlayer);
    connect(microsoftSignIn, &QPushButton::clicked, this, &Home::startMicrosoftSignIn);
    connect(microsoftDeviceSignIn, &QPushButton::clicked, this, &Home::startMicrosoftDeviceSignIn);
    connect(signOutMicrosoft, &QPushButton::clicked, this, &Home::signOutMicrosoftAccount);
    connect(copyDeviceCodeButton, &QPushButton::clicked, this, &Home::copyDeviceCode);
    connect(openDeviceUriButton, &QPushButton::clicked, this, &Home::openDeviceVerificationUri);
    connect(deviceCodeTimer, &QTimer::timeout, this, &Home::deviceCodeTick);
    connect(account, &QComboBox::currentIndexChanged, this, &Home::chooseAccount);
    connect(windowPreference, &QComboBox::currentIndexChanged, this, &Home::chooseWindowPreference);
    connect(sourceMode, &QComboBox::currentIndexChanged, this, &Home::chooseSourceMode);
    connect(copyReport, &QPushButton::clicked, this, &Home::copyDiagnostics);
    connect(newInstance, &QPushButton::clicked, this, &Home::createInstance);
    connect(importInstanceButton, &QPushButton::clicked, this, &Home::importInstance);
    connect(addModsButton, &QPushButton::clicked, this, &Home::addModsToInstance);
    connect(deleteInstance, &QPushButton::clicked, this, &Home::deleteSelectedInstance);
    connect(instance, &QComboBox::currentIndexChanged, this, &Home::chooseInstance);
    connect(assignJava, &QPushButton::clicked, this, &Home::assignSelectedInstanceJava);
    connect(followCheck, &QPushButton::clicked, this, &Home::followCheckedJava);
    connect(details, &QPushButton::clicked, this, &Home::showIssues);
    connect(rerunOnboarding, &QPushButton::clicked, this, [this] {
        if (onboardingLauncher) onboardingLauncher();
    });
    connect(check, &QPushButton::clicked, this, &Home::startCheck);
    connect(launch, &QPushButton::clicked, this, &Home::launchGame);
    connect(&launcher, &GameLauncher::phaseChanged, this, &Home::showPhase);
    connect(&watcher, &QFutureWatcher<Readiness>::finished, this, &Home::showReport);
    connect(&versionWatcher, &QFutureWatcher<Catalog>::finished, this,
            &Home::versionRefreshFinished);
    connect(&microsoftWatcher, &QFutureWatcher<MicrosoftAuthResult>::finished, this,
            &Home::microsoftSignInFinished);
    connect(&refreshWatcher, &QFutureWatcher<MicrosoftAuthResult>::finished, this,
            &Home::microsoftRefreshFinished);
    connect(&launchWatcher, &QFutureWatcher<LaunchPreparation>::finished, this,
            &Home::launchPreparationFinished);
    // 登录对象由后台任务共享持有：窗口关闭后任务仍能安全收尾，但界面更新只在
    // 窗口存活时执行（QPointer 防止窗口析构后访问已释放的控件）。
    microsoftAuth = std::make_shared<MicrosoftAuth>();
    // 设备码与阶段提示可能来自后台线程：排队回到界面线程再更新。
    microsoftAuth->setDeviceCodeHandler(
        [guard = QPointer<Home>(this)](const QString &userCode, const QUrl &verificationUri,
                                       int expiresInSeconds) {
            const auto uri = verificationUri.toString();
            if (!guard) return;
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, userCode, uri, expiresInSeconds] {
                    if (!guard || !guard->microsoftPending) return;
                    guard->showDeviceCode(userCode, uri, expiresInSeconds);
                },
                Qt::QueuedConnection);
        });
    microsoftAuth->setStatusHandler([guard = QPointer<Home>(this)](const QString &status) {
        if (!guard) return;
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, status] {
                // 设备码已经显示时保留代码，阶段提示只在还没拿到代码时出现。
                if (!guard || !guard->microsoftPending || !guard->microsoftDeviceHint.isEmpty())
                    return;
                guard->hint->setText(guard->elideLine(status));
            },
            Qt::QueuedConnection);
    });
    for (auto *field : {game, java}) {
        connect(field, &QLineEdit::textChanged, this, &Home::noteSelectionChange);
        connect(field, &QLineEdit::returnPressed, this, &Home::startCheck);
    }
    // 玩家名也是启动请求的一部分：准备期间改动身份时让旧的准备结果失效。
    connect(player, &QLineEdit::textChanged, this, &Home::cancelPendingLaunch);
    populateAccounts(accounts.selected().uuid);
    populateInstances();
    updateIdentityEditing();
    if (player->text().trimmed().isEmpty()) player->setText(QStringLiteral("Player"));
    game->setFocus();
    resetReport();
    restoreLastSelection();
    refreshInstanceJava();
    // 真实启动器才启用凭据持久化；自动化测试不触碰开发者的系统凭据库。
    if (microsoftSetup.enableCredentialPersistence) {
        microsoftAuth->setConfig(microsoftSetup.config);
        microsoftAuth->setHttp(microsoftSetup.http);
        microsoftAuth->setBrowser(microsoftSetup.browser);
        microsoftAuth->setCallbackFactory(microsoftSetup.callback);
        restoreMicrosoftAccounts();
    }
}

Home::~Home()
{
    // 析构期间不再接收启动阶段或后台准备的回调：launcher 成员析构收尾进程、后台
    // 准备任务完成时，失败报告等成员可能已经开始销毁，不能让回调进入 showPhase 或
    // 启动准备完成槽写已释放的成员、更新界面或创建新进程。明确断开与取消，不依赖
    // launcher/launchWatcher 的成员声明顺序。
    shuttingDown = true;
    disconnect(&launcher, nullptr, this, nullptr);
    disconnect(&launchWatcher, nullptr, this, nullptr);
    if (launchCancel) launchCancel->cancel();
    launchPreparing = false;
    watcher.cancel();
    watcher.waitForFinished();
    // 请求取消但不等后台任务：任务持有登录对象的共享所有权，窗口先安全退出，
    // 避免与可能在界面线程等待的浏览器/回调动作互相等待。
    if (microsoftAuth) microsoftAuth->cancel();
    // 自有任务池：只有已空闲时才释放；仍有被阻塞的任务（例如启动准备被闸门挡住）时不等待，
    // 交给任务自行收尾（有意泄漏池对象，同 GameLauncher::detach 策略），保证关闭/销毁窗口
    // 立即返回；进程退出时的有界清理与兜底由 main 负责。
    if (taskPool) {
        taskPool->clear();
        if (taskPool->waitForDone(0)) delete taskPool;
        taskPool = nullptr;
    }
}

void Home::setCatalogSetup(const CatalogSetup &setup)
{
    catalogSetup = setup;
}

void Home::setReadinessCheck(ReadinessCheck check)
{
    readinessCheck = std::move(check);
}

void Home::setReportHandler(std::function<void(const Readiness &)> handler)
{
    reportHandler = std::move(handler);
}

void Home::setVersionRefreshDelay(int milliseconds)
{
    versionRefreshDelay = qMax(0, milliseconds);
}

void Home::setInstallSetup(const InstallSetup &setup)
{
    installSetup = setup;
    populateSourceModes();
}

void Home::setImportSetup(const ImportSetup &setup)
{
    importSetup = setup;
}

void Home::setModDependencySetup(const ModDependencySetup &setup)
{
    modSetup = setup;
}

void Home::setWindowIntentHandler(std::function<void(WindowIntent)> handler)
{
    windowIntentHandler = std::move(handler);
}

void Home::setCloseHandler(std::function<void()> handler)
{
    closeHandler = std::move(handler);
}

void Home::setCancelableRegistry(CancelableRegistrar registrar, CancelableRemover remover)
{
    cancelableRegistrar = std::move(registrar);
    cancelableRemover = std::move(remover);
}

void Home::registerTask(const QString &slot, const QString &kind, const QString &label,
                        std::function<void()> cancel)
{
    if (!cancelableRegistrar) return;
    // 同一个槽位只保留一项登记：重新开始任务时先注销旧的，避免留下过期取消回调。
    if (!taskIds.value(slot).isEmpty()) unregisterTask(slot);
    taskIds.insert(slot, cancelableRegistrar(kind, label, std::move(cancel)));
}

void Home::unregisterTask(const QString &slot)
{
    const QString id = taskIds.take(slot);
    if (!id.isEmpty() && cancelableRemover) cancelableRemover(id);
}

bool Home::gameRunning() const
{
    return launcher.running();
}

void Home::detachGame()
{
    launcher.detach();
}

bool Home::cancelBackgroundWorkAndWait(int waitMs)
{
    // 取消所有自有后台工作：启动准备、检查、登录/刷新与版本刷新。
    cancelPendingLaunch();
    watcher.cancel();
    versionWatcher.cancel();
    refreshWatcher.cancel();
    launchWatcher.cancel();
    if (microsoftAuth) microsoftAuth->cancel();
    bool poolDone = true;
    if (taskPool) {
        taskPool->clear();
        // 自有任务池必须排空；就绪检查可能运行在外部/全局池（无法强制取消），
        // 仍在运行则返回 false，由 main 做有界兜底，避免析构时无限等待。
        poolDone = taskPool->waitForDone(waitMs);
    }
    return poolDone && !watcher.isRunning();
}

void Home::setOnboardingLauncher(std::function<void()> launcher)
{
    onboardingLauncher = std::move(launcher);
}

void Home::reloadExternalSettings()
{
    sourceSettings.load();
    populateSourceModes();
    if (microsoftSetup.enableCredentialPersistence) restoreMicrosoftAccounts();
}

void Home::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (versionRefreshScheduled) return;
    versionRefreshScheduled = true;
    // 刻意延迟版本查询：等首页先可操作，再在后台刷新官方版本清单。
    if (catalogSetup.fetch) QTimer::singleShot(versionRefreshDelay, this, &Home::refreshVersions);
}

void Home::closeEvent(QCloseEvent *event)
{
    // 关闭动作统一交给统一关闭确认流程（AppController::requestClose）：点 X 不再只隐藏窗口，
    // 不会留下另一个窗口或后台任务让进程残留。没有注入处理器时保持原有行为。
    if (closeHandler) {
        event->ignore();
        closeHandler();
        return;
    }
    QWidget::closeEvent(event);
}

void Home::refreshVersions()
{
    if (!catalogSetup.fetch || versionWatcher.isRunning()) return;
    CatalogSetup setup = catalogSetup;
    if (setup.cache.directory.isEmpty()) setup.cache = CatalogCache::defaults();
    versionWatcher.setFuture(loadCatalog(setup.fetch, setup.cache));
    // 版本清单取数可取消：退出时取消 watcher（在途网络取数由全局取消钩子中止）。
    registerTask(QStringLiteral("catalog"), QStringLiteral("catalog"), QStringLiteral("版本清单"), [this] {
        versionWatcher.cancel();
    });
}

void Home::versionRefreshFinished()
{
    unregisterTask(QStringLiteral("catalog"));
    const auto result = versionWatcher.result();
    // 刷新失败不改写首页：本地实例仍可检查并启动，版本浏览窗口会自行提示失败并重试。
    if (!result.ok()) return;
    // 只补充空闲首页的提示；玩家已经作出的选择、就绪状态和提示都不改写。
    if (!game->text().trimmed().isEmpty() || watcher.isRunning() || launcher.running()
        || launchPreparing || hint->text() != idleHint)
        return;
    hint->setText(QStringLiteral("后台已刷新官方版本清单：共 %1 个版本，最新正式版 %2。")
                      .arg(result.versions.size())
                      .arg(result.latestRelease));
}

void Home::setMicrosoftAuthSetup(const MicrosoftAuthSetup &setup)
{
    microsoftSetup = setup;
}

void Home::setLaunchPreparation(LaunchPrepare prepare)
{
    launchPrepare = std::move(prepare);
}

QString Home::microsoftAccountKey(const QString &uuid)
{
    return QStringLiteral("msa:") + uuid;
}

void Home::setAccountSelectionHandler(std::function<void()> handler)
{
    accountSelectionHandler = std::move(handler);
}

QString Home::loadCredentialSelection() const
{
    return ::loadCredentialSelection();
}

void Home::saveCredentialSelection()
{
    if (!microsoftSetup.enableCredentialPersistence) return;
    if (::saveCredentialSelection(selectedMicrosoftKey) && accountSelectionHandler)
        accountSelectionHandler();
}

void Home::restoreMicrosoftAccounts()
{
    if (!microsoftSetup.enableCredentialPersistence || !microsoftSetup.config.configured()) return;
    QString error;
    QVector<StoredMicrosoftAccount> stored;
    if (!credentialStore.loadAccounts(&stored, &error)) {
        hint->setText(QStringLiteral("无法读取已保存的微软登录凭据：%1").arg(error));
        return;
    }
    microsoftAccounts = stored;
    selectedMicrosoftKey = loadCredentialSelection();
    if (selectedMicrosoftKey.isEmpty() && !microsoftAccounts.isEmpty())
        selectedMicrosoftKey = microsoftAccounts.first().key;
    populateAccounts(selectedMicrosoftKey.isEmpty()
                         ? accounts.selected().uuid
                         : microsoftAccountKey(selectedMicrosoftKey));
    if (microsoftAccounts.isEmpty()) return;
    QString refreshToken;
    for (const auto &saved : microsoftAccounts) {
        if (saved.key == selectedMicrosoftKey) {
            refreshToken = saved.refreshToken;
            break;
        }
    }
    if (refreshToken.isEmpty()) return;
    // 启动时静默刷新；失败时保留账号并要求重新登录，不自动改用离线身份。
    const auto auth = microsoftAuth;
    refreshWatcher.setFuture(
        QtConcurrent::run(taskPool, [auth, refreshToken] { return auth->refresh(refreshToken); }));
    registerTask(QStringLiteral("auth-refresh"), QStringLiteral("auth"), QStringLiteral("微软登录"), [this] {
        if (microsoftAuth) microsoftAuth->cancel();
    });
}

void Home::microsoftRefreshFinished()
{
    unregisterTask(QStringLiteral("auth-refresh"));
    const auto result = refreshWatcher.result();
    if (result.ok()) {
        for (auto &saved : microsoftAccounts) {
            if (saved.key == selectedMicrosoftKey || saved.uuid == result.identity.uuid) {
                saved = StoredMicrosoftAccount::fromIdentity(result.identity);
                selectedMicrosoftKey = saved.key;
                break;
            }
        }
        microsoftIdentity = result.identity;
        microsoftChosen = true;
        microsoftNeedsRelogin = false;
        saveCredentialSelection();
        QString error;
        credentialStore.saveAccounts(microsoftAccounts, &error);
        populateAccounts(microsoftAccountKey(microsoftIdentity.uuid));
        hint->setText(elideLine(QStringLiteral(
            "已自动恢复微软账号 %1 的登录状态（凭据保护：%2）。")
                                    .arg(microsoftIdentity.name, credentialStore.protectionLevel())));
        return;
    }
    // 刷新失败绝不自动切到离线账号：保留所选的微软账号并要求重新登录，
    // 在线访问令牌保持为空，启动前会阻止以离线身份冒充该玩家。
    if (selectedMicrosoftKey.isEmpty() && !microsoftAccounts.isEmpty()) {
        bool found = false;
        for (const auto &saved : microsoftAccounts) {
            if (saved.key == selectedMicrosoftKey) { found = true; break; }
        }
        if (!found) selectedMicrosoftKey = microsoftAccounts.first().key;
    } else if (!microsoftAccounts.isEmpty()) {
        selectedMicrosoftKey = microsoftAccounts.first().key;
    }
    microsoftNeedsRelogin = !microsoftAccounts.isEmpty();
    microsoftChosen = microsoftNeedsRelogin;
    microsoftIdentity = MicrosoftIdentity{};
    if (microsoftNeedsRelogin) {
        populateAccounts(microsoftAccountKey(selectedMicrosoftKey));
        saveCredentialSelection();
    } else {
        populateAccounts(accounts.selected().uuid);
    }
    showMicrosoftFailure(result);
    if (microsoftNeedsRelogin) {
        description->setText(QStringLiteral("恢复建议：") + result.suggestion
                             + QStringLiteral("；当前微软账号需重新登录，不会自动改用离线身份。"));
    }
}

void Home::signOutMicrosoftAccount()
{
    if (!microsoftChosen || !microsoftIdentity.isValid()) return;
    const auto key = microsoftIdentity.uuid;
    QVector<StoredMicrosoftAccount> remaining;
    for (const auto &saved : microsoftAccounts) {
        if (saved.key != key) remaining.append(saved);
    }
    microsoftAccounts = remaining;
    QString error;
    credentialStore.removeAccount(key, &error);
    microsoftIdentity = MicrosoftIdentity{};
    microsoftChosen = false;
    microsoftNeedsRelogin = false;
    selectedMicrosoftKey = microsoftAccounts.isEmpty() ? QString()
                                                                     : microsoftAccounts.first().key;
    saveCredentialSelection();
    populateAccounts(accounts.selected().uuid);
    hint->setText(QStringLiteral("已退出微软账号并删除本机保存的登录凭据；当前回到离线账号。"));
}

void Home::showDeviceCode(const QString &code, const QString &verificationUri, int expiresIn)
{
    microsoftDeviceCode = code;
    microsoftDeviceUri = verificationUri;
    microsoftDeviceRemaining = qMax(0, expiresIn);
    deviceCodePanel->show();
    updateDeviceCodeUi();
    deviceCodeTimer->start();
    const auto message = QStringLiteral(
        "在浏览器打开 %1 并输入代码 %2（%3 秒内有效）；登录期间启动器保持可操作。")
        .arg(verificationUri, code)
        .arg(microsoftDeviceRemaining);
    microsoftDeviceHint = message;  // 完整保存，供诊断与测试核对
    hint->setText(message);
}

void Home::updateDeviceCodeUi()
{
    deviceCodeValue->setText(microsoftDeviceCode);
    copyDeviceCodeButton->setEnabled(!microsoftDeviceCode.isEmpty());
    openDeviceUriButton->setEnabled(!microsoftDeviceUri.isEmpty());
    deviceCodeCountdown->setText(
        QStringLiteral("剩余 %1 秒").arg(microsoftDeviceRemaining));
}

void Home::deviceCodeTick()
{
    if (!microsoftPending || microsoftDeviceCode.isEmpty()) {
        deviceCodeTimer->stop();
        return;
    }
    microsoftDeviceRemaining = qMax(0, microsoftDeviceRemaining - 1);
    updateDeviceCodeUi();
    if (microsoftDeviceRemaining == 0) {
        deviceCodeTimer->stop();
        diagnostics::append(QStringLiteral("auth"), QStringLiteral("设备码已过期，主动取消"));
        // 按 expires_in 立即取消并提示重新获取设备码，不切换身份。
        microsoftCancelRequested = true;
        microsoftCancelReason = QStringLiteral("设备码已过期，请重新获取设备码。");
        microsoftAuth->cancel();
        hideDeviceCodePanel();
        showMicrosoftFailure(MicrosoftAuthResult{
            MicrosoftAuthFailure::RequestFailed, {},
            QStringLiteral("设备码已过期，请重新获取设备码。"),
            QStringLiteral("点击「设备码登录」重新获取；本次没有切换身份。")});
    }
}

void Home::hideDeviceCodePanel()
{
    deviceCodeTimer->stop();
    deviceCodePanel->hide();
    microsoftDeviceCode.clear();
    microsoftDeviceUri.clear();
    microsoftDeviceRemaining = 0;
    updateDeviceCodeUi();
}

void Home::copyDeviceCode()
{
    if (microsoftDeviceCode.isEmpty()) return;
    if (auto *clipboard = QGuiApplication::clipboard())
        clipboard->setText(microsoftDeviceCode);
    hint->setText(QStringLiteral("设备码已复制到剪贴板。"));
}

void Home::openDeviceVerificationUri()
{
    if (microsoftDeviceUri.isEmpty()) return;
    QDesktopServices::openUrl(QUrl(microsoftDeviceUri));
}

void Home::startMicrosoftSignIn()
{
    beginMicrosoftSignIn(MicrosoftAuthMode::Auto);
}

void Home::startMicrosoftDeviceSignIn()
{
    beginMicrosoftSignIn(MicrosoftAuthMode::DeviceCode);
}

void Home::beginMicrosoftSignIn(MicrosoftAuthMode mode)
{
    cancelPendingLaunch();
    if (microsoftPending) {
        // 取消对两种时机都生效：后台线程已开始等待，或还没真正开始。
        microsoftCancelRequested = true;
        microsoftAuth->cancel();
        hideDeviceCodePanel();
        hint->setText(QStringLiteral("正在取消微软登录…"));
        diagnostics::append(QStringLiteral("auth"), QStringLiteral("玩家取消微软登录"));
        return;
    }
    hideDeviceCodePanel();
    // 每次登录都从当前接缝重新配置：接入配置可能在两次尝试之间变化，
    // 缺少 Client ID 时 signIn() 会直接说明原因，不发出任何请求。
    microsoftAuth->setConfig(microsoftSetup.config);
    microsoftAuth->setHttp(microsoftSetup.http);
    microsoftAuth->setBrowser(microsoftSetup.browser);
    microsoftAuth->setCallbackFactory(microsoftSetup.callback);
    microsoftAuth->resetCancellation();
    microsoftCancelRequested = false;
    microsoftCancelReason.clear();
    microsoftPending = true;
    microsoftDeviceHint.clear();
    microsoftSignIn->setText(QStringLiteral("取消登录"));
    microsoftDeviceSignIn->setText(QStringLiteral("取消登录"));
    account->setEnabled(false);
    launch->setEnabled(false);
    hint->setText(mode == MicrosoftAuthMode::DeviceCode
                      ? QStringLiteral("正在获取设备码…")
                      : QStringLiteral("正在打开系统浏览器完成微软登录…"));
    diagnostics::append(QStringLiteral("auth"),
                        mode == MicrosoftAuthMode::DeviceCode
                            ? QStringLiteral("开始设备码登录")
                            : QStringLiteral("开始浏览器登录（授权码 + PKCE）"));
    // 后台任务与窗口共享登录对象：窗口先关闭时任务仍能收尾且不会访问窗口。
    auto auth = microsoftAuth;
    microsoftWatcher.setFuture(
        QtConcurrent::run(taskPool, [auth, mode] { return auth->signIn(mode); }));
    // 登录可取消：取消回调与关闭/退出都让 MicrosoftAuth 立即结束等待（环回回调与设备码轮询）。
    registerTask(QStringLiteral("auth-signin"), QStringLiteral("auth"), QStringLiteral("微软登录"), [this] {
        microsoftCancelRequested = true;
        if (microsoftAuth) microsoftAuth->cancel();
    });
}

void Home::microsoftSignInFinished()
{
    unregisterTask(QStringLiteral("auth-signin"));
    microsoftPending = false;
    microsoftDeviceHint.clear();
    hideDeviceCodePanel();
    microsoftSignIn->setText(QStringLiteral("登录微软账号"));
    microsoftDeviceSignIn->setText(QStringLiteral("设备码登录"));
    account->setEnabled(true);
    const auto result = microsoftWatcher.result();
    if (microsoftCancelRequested) {
        // 玩家已要求取消：即使后台此刻刚好成功，也不切换身份。
        microsoftCancelRequested = false;
        MicrosoftAuthResult cancelled;
        cancelled.failure = MicrosoftAuthFailure::Cancelled;
        cancelled.reason = microsoftCancelReason.isEmpty()
            ? QStringLiteral("已取消微软登录，本次没有切换身份。")
            : microsoftCancelReason;
        microsoftCancelReason.clear();
        cancelled.suggestion =
            QStringLiteral("可以重新登录微软账号，或手动改选已保存的离线账号。");
        showMicrosoftFailure(cancelled);
        launch->setEnabled(report.ready() && !launcher.running() && !launchPreparing);
        return;
    }
    if (result.ok()) {
        // 登录成功：记住这次会话的在线身份并自动选中它。
        microsoftIdentity = result.identity;
        microsoftChosen = true;
        microsoftNeedsRelogin = false;
        if (microsoftSetup.enableCredentialPersistence) {
            const StoredMicrosoftAccount stored =
                StoredMicrosoftAccount::fromIdentity(result.identity);
            QString error;
            if (credentialStore.upsertAccount(stored, &error)) {
                bool found = false;
                for (auto &existing : microsoftAccounts) {
                    if (existing.key == stored.key) {
                        existing = stored;
                        found = true;
                        break;
                    }
                }
                if (!found) microsoftAccounts.append(stored);
                selectedMicrosoftKey = stored.key;
                saveCredentialSelection();
            } else {
                hint->setText(QStringLiteral(
                    "微软登录成功，但登录凭据未能持久化（%1）；重启后需要重新登录。").arg(error));
            }
        }
        populateAccounts(microsoftAccountKey(microsoftIdentity.uuid));
        updateIdentityEditing();
        setBadge(QStringLiteral("微软账号已登录"), false);
        title->setText(QStringLiteral("已连接微软账号"));
        description->setText(
            QStringLiteral("在线身份已由 Minecraft 官方服务确认：%1").arg(microsoftIdentity.name));
        hint->setText(elideLine(
            QStringLiteral("将以微软账号 %1 启动；登录凭据只用于启动游戏，不会显示或写入日志。")
                .arg(microsoftIdentity.name)));
    } else {
        showMicrosoftFailure(result);
    }
    launch->setEnabled(report.ready() && !launcher.running() && !launchPreparing
                       && !microsoftPending);
}

void Home::showMicrosoftFailure(const MicrosoftAuthResult &result)
{
    const auto reason = redactSecrets(
        result.reason.isEmpty() ? QStringLiteral("微软登录没有完成。") : result.reason);
    const auto suggestion =
        result.suggestion.isEmpty()
            ? QStringLiteral("可以重试微软登录，或手动改选已保存的离线账号。")
            : result.suggestion;
    // 失败说明与恢复建议都进脱敏诊断；不显示、不复制任何令牌或授权码。
    failureReport = QStringList{
        QStringLiteral("原因：") + reason,
        QStringLiteral("恢复建议：") + suggestion,
        QStringLiteral("身份选择：保持原来的选择；登录失败不会自动改用离线身份。"),
    };
    issues = failureReport;
    details->show();
    copyReport->show();
    setBadge(QStringLiteral("微软登录未完成"), true);
    title->setText(QStringLiteral("微软登录未完成"));
    hint->setText(elideLine(reason));
    description->setText(QStringLiteral("恢复建议：") + suggestion);
}

void Home::updateIdentityEditing()
{
    const bool online = microsoftChosen && microsoftIdentity.isValid();
    signOutMicrosoft->setVisible(online && microsoftSetup.enableCredentialPersistence);
    // 在线身份由微软账号决定，不能被当作离线玩家名保存或编辑。
    player->setReadOnly(online);
    saveAccount->setEnabled(!online);
    player->setToolTip(
        online ? QStringLiteral("当前使用微软账号提供的在线身份；切换到离线账号后可编辑玩家名")
               : QStringLiteral("用于设置本地玩家名"));
}

void Home::chooseWindowPreference(int index)
{
    if (index < 0) return;
    const auto preference = WindowPreference(windowPreference->itemData(index).toInt());
    windowPolicy.setPreference(preference);
    windowSettings.save(preference);
}

void Home::populateSourceModes()
{
    if (!sourceMode) return;
    sourceMode->blockSignals(true);
    sourceMode->clear();
    const auto preferred = installSetup.source.preferred;
    sourceMode->addItem(QStringLiteral("自动（首选%1）").arg(downloadSourceName(preferred)),
                        int(DownloadSourceMode::Auto));
    sourceMode->addItem(QStringLiteral("仅官方源"), int(DownloadSourceMode::OfficialOnly));
    sourceMode->addItem(QStringLiteral("仅 BMCLAPI"), int(DownloadSourceMode::BmclApiOnly));
    const auto mode = sourceSettings.hasSavedChoice() ? sourceSettings.mode()
                                                      : installSetup.source.mode;
    sourceMode->setCurrentIndex(qMax(0, sourceMode->findData(int(mode))));
    sourceMode->blockSignals(false);
}

void Home::chooseSourceMode(int index)
{
    if (index < 0) return;
    const auto mode = static_cast<DownloadSourceMode>(sourceMode->itemData(index).toInt());
    QString error;
    if (!sourceSettings.save(mode, &error)) {
        populateSourceModes();  // 保存失败时回到实际生效的设置
        if (hint) hint->setText(QStringLiteral("下载源设置未能保存：%1").arg(error));
        return;
    }
    if (hint)
        hint->setText(QStringLiteral("下载源已保存为%1；重启后沿用。")
                          .arg(sourceSettings.policy(installSetup.source.preferred).name()));
}

// 玩家在首页选择的来源策略：保存过的选择优先，否则沿用调用方给定的策略
// （例如环境变量 LAUNCHER_SOURCE 或测试显式锁定的来源）。
DownloadSourcePolicy Home::sourcePolicy() const
{
    if (sourceSettings.hasSavedChoice())
        return sourceSettings.policy(installSetup.source.preferred);
    return installSetup.source;
}

void Home::handleWindowIntent(WindowIntent intent)
{
    // 完全退出模式：先把运行中的游戏交给系统，启动器退出时才不会结束它。
    if (intent == WindowIntent::Quit) launcher.detach();
    if (windowIntentHandler) windowIntentHandler(intent);
}

QString Home::diagnosticsText() const
{
    // 显示与复制使用同一份文本，并且都经过脱敏。
    const auto stageLog = diagnostics::recentText();
    const auto base = redactSecrets(failureReport.join('\n'));
    return stageLog.isEmpty() ? base : base + QStringLiteral("\n\n阶段诊断：\n") + stageLog;
}

void Home::copyDiagnostics()
{
    QGuiApplication::clipboard()->setText(diagnosticsText());
    hint->setText(QStringLiteral("已复制脱敏后的诊断信息：其中不含访问令牌、刷新令牌或登录凭据。"));
}

QString Home::runningHint() const
{
    switch (windowPolicy.preference()) {
    case WindowPreference::Keep:
        return QStringLiteral("窗口保持原样；关闭游戏后可再次启动。");
    case WindowPreference::HideUntilExit:
        return QStringLiteral("启动器窗口将隐藏，游戏结束或崩溃后恢复。");
    case WindowPreference::QuitOnSuccess:
        return QStringLiteral("启动器将完全退出，游戏独立继续运行。");
    }
    return {};
}

void Home::openCatalog()
{
    // 同一个浏览窗口只保留一个；关闭后按需重建。
    if (auto *existing = findChild<CatalogDialog *>("catalogDialog")) {
        existing->show();
        existing->raise();
        existing->activateWindow();
        return;
    }
    CatalogSetup setup = catalogSetup;
    if (setup.cache.directory.isEmpty()) setup.cache = CatalogCache::defaults();
    // 现有游戏目录只用于判断可复用内容；安装目标是启动器管理的目录。
    if (setup.reuseRoot.isEmpty()) setup.reuseRoot = game->text();
    InstallSetup install = installSetup;
    // 首页选择的下载源同时作用于版本清单、版本描述与安装文件。
    const auto policy = sourcePolicy();
    setup.source = policy;
    install.source = policy;
    if (install.systemJava.isEmpty()) install.systemJava = java->text();
    auto *dialog = new CatalogDialog(setup, install, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &CatalogDialog::installed, this, &Home::installedVersion);
    connect(dialog, &CatalogDialog::installStatusChanged, this,
            [this](const QString &status) { hint->setText(elideLine(status)); });
    dialog->show();
}

// 安装完成后直接使用新版本：填好游戏目录与 Java，按现有检查流程确认文件，
// 再为它建立实例（与工单 02 的自动建实例行为一致）。
void Home::installedVersion(const QString &versionDirectory, const QString &javaExecutable)
{
    if (versionDirectory.isEmpty()) return;
    // 从安装窗口读取待放置的模组（Forge+OptiFine 组合）；独立安装为空。
    pendingModPlacements.clear();
    if (auto *dialog = qobject_cast<CatalogDialog *>(sender()))
        pendingModPlacements = dialog->installedModPlacements();
    pendingModVersionDirectory = versionDirectory;
    game->setText(QDir::toNativeSeparators(versionDirectory));
    if (!javaExecutable.isEmpty()) java->setText(QDir::toNativeSeparators(javaExecutable));
    installSummary = hint->text();
    pendingInstanceAfterInstall = true;
    hint->setText(QStringLiteral("安装完成，正在检查 %1…")
                      .arg(QFileInfo(versionDirectory).fileName()));
    startCheck();
}

void Home::selectGame()
{
    cancelPendingLaunch();
    const auto choice = QFileDialog::getExistingDirectory(this, "选择游戏根目录或具体版本文件夹", game->text());
    if (!choice.isEmpty()) game->setText(QDir::toNativeSeparators(choice));
}

void Home::selectJava()
{
    cancelPendingLaunch();
    const auto choice = QFileDialog::getOpenFileName(this, "选择 Java 可执行文件", java->text());
    if (!choice.isEmpty()) java->setText(QDir::toNativeSeparators(choice));
}

// 重启后优先展示本地有效选择：上次的实例就是本地已保存的游戏目录、Java 与实例。
// 已失效的选择不自动使用，交给玩家重新选择。
void Home::restoreLastSelection()
{
    const auto restored = instances.selected();
    if (!restored.isValid()) return;
    if (!QFileInfo(restored.versionDirectory).isDir()) {
        setBadge(QStringLiteral("需要处理"), true);
        hint->setText(QStringLiteral("上次选择的实例「%1」对应的游戏版本目录已不存在（%2）。"
                                     "请重新选择游戏目录，或重新检查后为它建立实例。")
                          .arg(restored.name, QDir::toNativeSeparators(restored.versionDirectory)));
        return;
    }
    game->setText(QDir::toNativeSeparators(restored.versionDirectory));
    if (QFileInfo(restored.javaExecutable).isFile())
        java->setText(QDir::toNativeSeparators(restored.javaExecutable));
    setBadge(QStringLiteral("恢复上次实例"), false);
    hint->setText(QStringLiteral("已恢复上次的实例「%1」，正在核对本地文件；"
                                 "可直接改选其他实例或账号。")
                      .arg(restored.name));
    restorePending = true;
    // 首帧绘制后才开始必要的本地检查，冷启动不会被检查或后台取数拖慢。
    QTimer::singleShot(0, this, &Home::startRestoreCheck);
}

// 玩家主动改选实例：填入该实例记录的游戏版本与 Java，并按必要条件检查它。
// 检查在后台进行，窗口保持可操作。
void Home::applyInstanceSelection(const GameInstance &item)
{
    if (!item.isValid()) return;
    if (!QFileInfo(item.versionDirectory).isDir()) {
        noteSelectionChange();
        setBadge(QStringLiteral("需要处理"), true);
        hint->setText(QStringLiteral("实例「%1」对应的游戏版本目录已不存在（%2）。"
                                     "请重新选择游戏目录，或重新检查后为它建立实例。")
                          .arg(item.name, QDir::toNativeSeparators(item.versionDirectory)));
        refreshInstanceJava();
        return;
    }
    noteSelectionChange();
    game->setText(QDir::toNativeSeparators(item.versionDirectory));
    if (QFileInfo(item.javaExecutable).isFile())
        java->setText(QDir::toNativeSeparators(item.javaExecutable));
    hint->setText(QStringLiteral("已选择实例「%1」；启动时使用它自己的存档、模组和配置。")
                      .arg(item.name));
    beginCheck(true);
    refreshInstanceJava();
}

// 玩家改动游戏目录或 Java：正在进行的自动检查结果随即作废，避免迟到结果覆盖新选择。
void Home::noteSelectionChange()
{
    cancelPendingLaunch();
    ++selectionEpoch;
    restorePending = false;
    resetReport();
}

void Home::startRestoreCheck()
{
    if (!restorePending) return;
    restorePending = false;
    beginCheck(true);
}

void Home::resetReport()
{
    report = Readiness{};
    issues.clear();
    failureReport.clear();
    details->hide();
    copyReport->hide();
    newInstance->setEnabled(false);
    setBadge(QStringLiteral("等待检查"), false);
    title->setText("启动前检查");
    description->setText("选择本地原版游戏和 Java，检查所需文件。");
    hint->setText("检查不会修改文件，也不会启动游戏。");
    idleHint = hint->text();
    check->setIcon(QIcon(":/inspect.svg"));
    check->setText(" 开始检查");
    launch->setEnabled(false);
}

void Home::setBadge(const QString &text, bool needsAttention)
{
    badge->setStyleSheet(needsAttention
        ? badgeStyle(kde_theme::SemanticColor::Warning)
        : badgeStyle(kde_theme::SemanticColor::Success));
    badge->setText(text);
}

QString Home::elideLine(const QString &text) const
{
    return hint->fontMetrics().elidedText(text, Qt::ElideMiddle, qMax(220, hint->width()));
}

void Home::setBusy(bool busy)
{
    game->setEnabled(!busy);
    java->setEnabled(!busy);
    browseGame->setEnabled(!busy);
    browseJava->setEnabled(!busy);
    instance->setEnabled(!busy);
    newInstance->setEnabled(!busy);
    importInstanceButton->setEnabled(!busy);
    addModsButton->setEnabled(!busy && instances.hasSelection());
    deleteInstance->setEnabled(!busy && instances.hasSelection());
    assignJava->setEnabled(!busy && instance->currentIndex() >= 0
                           && !java->text().trimmed().isEmpty());
    followCheck->setEnabled(!busy
                            && instances.instance(instance->currentData().toString())
                                   .hasJavaChoice());
    check->setEnabled(true);
}

void Home::startCheck()
{
    cancelPendingLaunch();
    if (!game->isEnabled()) {
        watcher.cancel();
        check->setEnabled(false);
        return;
    }
    if (game->text().isEmpty()) selectGame();
    if (game->text().isEmpty()) return;
    if (java->text().isEmpty()) selectJava();
    if (java->text().isEmpty()) return;
    resetReport();
    setBusy(true);
    setBadge(QStringLiteral("检查中"), false);
    title->setText("正在检查本地文件");
    description->setText("正在核对客户端、依赖库和游戏资源…");
    check->setIcon({});
    check->setText("取消检查");
    beginCheck(false);
}

// 检查当前选择。自动检查（恢复上次实例、切换实例）不锁住窗口操作，
// 玩家可以随时改选；结果返回时若选择已经变化，迟到的结果会被丢弃。
void Home::beginCheck(bool automatic)
{
    const auto gamePath = game->text().trimmed();
    const auto javaPath = java->text().trimmed();
    if (gamePath.isEmpty() || javaPath.isEmpty()) {
        if (automatic) hint->setText(QStringLiteral("请先选择游戏目录和 Java 运行时。"));
        return;
    }
    automaticCheck = automatic;
    checkEpoch = selectionEpoch;
    if (automatic) {
        setBadge(QStringLiteral("检查中"), false);
        title->setText(QStringLiteral("正在检查当前实例"));
        description->setText(QStringLiteral("正在核对客户端、依赖库和游戏资源…"));
        check->setIcon({});
        check->setText(" 开始检查");
    }
    watcher.setFuture(readinessCheck ? readinessCheck(gamePath, javaPath)
                                     : checkLocalGame(gamePath, javaPath));
    // 就绪检查可取消：取消回调请求 watcher 取消；完成/取消后由 showReport 注销。
    registerTask(QStringLiteral("readiness"), QStringLiteral("readiness"), QStringLiteral("就绪检查"), [this] {
        watcher.cancel();
    });
}

void Home::showReport()
{
    unregisterTask(QStringLiteral("readiness"));
    const bool automatic = automaticCheck;
    const bool stale = automatic && selectionEpoch != checkEpoch;
    automaticCheck = false;
    if (!automatic) setBusy(false);
    if (watcher.isCanceled()) {
        pendingModPlacements.clear();
        resetReport();
        hint->setText("检查已取消，本地文件保持原样。");
        return;
    }
    // 玩家已经改选：迟到结果不覆盖当前选择，也不改写提示与启动状态。
    if (stale) {
        pendingModPlacements.clear();
        return;
    }
    resetReport();
    const auto result = watcher.result();
    if (!result.versionChoices.isEmpty()) {
        QStringList names;
        for (const auto &dir : result.versionChoices) names << QFileInfo(dir).fileName();
        const auto version = QInputDialog::getItem(this, "选择游戏版本", "此目录中有多个版本", names, 0, false);
        if (version.isEmpty()) return;
        game->setText(QDir::toNativeSeparators(result.versionChoices.at(names.indexOf(version))));
        startCheck();
        return;
    }
    check->setText(" 重新检查");
    report = result;
    if (result.ready() && !result.javaExecutable.isEmpty()) lastCheckedJava = result.javaExecutable;
    newInstance->setEnabled(result.ready());
    if (result.ready()) selectInstanceForVersion(result.versionDirectory);
    launch->setEnabled(result.ready() && !launcher.running() && !launchPreparing
                       && !microsoftPending);
    if (result.ready()) {
        setBadge(QStringLiteral("文件检查通过"), false);
        title->setText("本地文件检查通过");
        const auto note = result.notes.join("；");
        hint->setText(note.isEmpty() ? QStringLiteral("尚未启动游戏，兼容性待实际验证。")
                                     : elideLine(note) + "；兼容性待实际验证。");
        if (pendingInstanceAfterInstall) {
            pendingInstanceAfterInstall = false;
            if (ensureInstance()) {
                QString modNote;
                if (!pendingModPlacements.isEmpty()
                    && result.versionDirectory == pendingModVersionDirectory) {
                    // Forge+OptiFine：把已核对的官方安装包放进实例自己的 mods/；
                    // 只新增这一个文件，已有存档、配置与其他模组保持不变。
                    const auto chosenInstance = instances.selected();
                    QStringList placed;
                    QStringList problems;
                    for (const auto &mod : pendingModPlacements) {
                        QString placedPath;
                        QString error;
                        if (placeOptiFineMod(mod.sourcePath, mod.sha1, mod.size,
                                             chosenInstance.modsDirectory(), mod.fileName,
                                             &placedPath, &error))
                            placed << mod.fileName;
                        else
                            problems << error;
                    }
                    pendingModPlacements.clear();
                    if (!placed.isEmpty())
                        modNote = QStringLiteral("；OptiFine 模组已放入实例 mods/%1")
                                      .arg(placed.join(QStringLiteral("、")));
                    if (!problems.isEmpty())
                        modNote += QStringLiteral("；OptiFine 模组未放置：%1（实例其他内容保持原样）")
                                       .arg(problems.join(QStringLiteral("；")));
                } else {
                    pendingModPlacements.clear();
                }
                hint->setText((installSummary.isEmpty()
                                   ? QStringLiteral("安装完成，已准备可启动的游戏实例。")
                                   : installSummary + QStringLiteral("；已准备可启动的游戏实例。"))
                              + modNote);
            } else {
                pendingModPlacements.clear();
            }
        }
    } else {
        pendingInstanceAfterInstall = false;
        pendingModPlacements.clear();
        issues = result.issues;
        details->show();
        setBadge(QStringLiteral("需要处理"), true);
        title->setText(QStringLiteral("发现 %1 个问题").arg(issues.size()));
        hint->setText(elideLine(issues.first()));
    }
    if (!importNotice.isEmpty()) {
        hint->setText(elideLine(hint->text() + "  " + importNotice));
        importNotice.clear();
    }
    QStringList info;
    if (!result.version.isEmpty()) info << "Minecraft " + result.version;
    if (!result.loaderVersion.isEmpty())
        info << result.loaderName + " " + result.loaderVersion;
    if (!result.javaVersion.isEmpty()) {
        // 显示实际生效的 Java 版本与架构；未声明架构时如实说明，而不是猜一个。
        info << (result.javaArchitecture.isEmpty()
                     ? QStringLiteral("Java %1（架构未核验）").arg(result.javaVersion)
                     : QStringLiteral("Java %1（%2）").arg(result.javaVersion,
                                                          result.javaArchitecture));
    }
    description->setText(info.isEmpty() ? QStringLiteral("请核对所选目录和文件后重试。")
                                        : info.join("   ·   "));
    if (reportHandler) reportHandler(report);
    refreshInstanceJava();
}

void Home::showIssues()
{
    cancelPendingLaunch();
    QDialog dialog(this);
    dialog.setWindowTitle("检查详情");
    dialog.setStyleSheet(kde_theme::paletteStyleSheet(QGuiApplication::palette()) + QStringLiteral(" QPushButton {min-width:80px;min-height:34px;}"));
    dialog.resize(620, 330);
    auto *layout = new QVBoxLayout(&dialog);
    auto *report = new QPlainTextEdit;
    report->setObjectName("issueReport");
    report->setReadOnly(true);
    report->setPlainText(issues.join("\n\n"));
    layout->addWidget(report);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

void Home::populateInstances()
{
    const QSignalBlocker block(instance);
    instance->clear();
    const auto selected = instances.selected();
    int chosen = -1;
    const auto saved = instances.instances();
    for (int index = 0; index < saved.size(); ++index) {
        const auto &item = saved.at(index);
        instance->addItem(QStringLiteral("%1 · %2").arg(item.name, item.gameVersion), item.id);
        if (item.id == selected.id) chosen = index;
    }
    instance->setCurrentIndex(chosen);
    addModsButton->setEnabled(chosen >= 0);
    deleteInstance->setEnabled(chosen >= 0);
    refreshInstanceJava();
}

void Home::createInstance()
{
    cancelPendingLaunch();
    if (!report.ready()) {
        hint->setText(QStringLiteral("请先完成文件检查，再为当前游戏版本新建实例。"));
        return;
    }
    bool accepted = false;
    const auto name = QInputDialog::getText(this, "新建游戏实例", "实例名称（留空则使用版本号）",
                                            QLineEdit::Normal, instanceName(), &accepted);
    if (!accepted) return;
    QString error;
    const auto created = instances.create(
        {report.versionDirectory, name, report.javaExecutable}, &error);
    if (!created.isValid()) {
        hint->setText(error.isEmpty() ? QStringLiteral("无法创建游戏实例") : error);
        return;
    }
    populateInstances();
    const int index = instance->findData(created.id);
    if (index >= 0) instance->setCurrentIndex(index);
    hint->setText(QStringLiteral("已创建实例 %1；存档、模组和配置保存在它自己的目录。")
                      .arg(created.name));
}

void Home::importInstance()
{
    cancelPendingLaunch();
    // 导入与检查共用同一套 Java 选择：检查通过时用核对过的可执行文件。
    auto javaRuntime = report.javaExecutable;
    if (javaRuntime.isEmpty()) {
        const QFileInfo selection(java->text().trimmed());
        if (selection.isDir()) {
            javaRuntime = selection.absoluteFilePath() + "/bin/java";
#ifdef Q_OS_WIN
            javaRuntime += ".exe";
#endif
        } else {
            javaRuntime = selection.absoluteFilePath();
        }
    }
    ImportDialog dialog(&instances, javaRuntime, importSetup, this);
    if (!game->text().trimmed().isEmpty()) dialog.setSource(game->text().trimmed());
    if (dialog.exec() != QDialog::Accepted || !dialog.wasImported()) {
        hint->setText(QStringLiteral("已取消导入；原件和已有实例保持原样。"));
        return;
    }
    const auto created = dialog.importedInstance();
    populateInstances();
    const int index = instance->findData(created.id);
    if (index >= 0) instance->setCurrentIndex(index);
    importNotice = QStringLiteral("已导入实例 %1：只复制了选定的存档、模组和配置，"
                                  "原件保持原样。")
                       .arg(created.name);
    // 导入的实例复用来源版本目录：把首页指向它，检查通过后即可从新实例启动。
    game->setText(QDir::toNativeSeparators(created.versionDirectory));
    startCheck();
}

void Home::addModsToInstance()
{
    cancelPendingLaunch();
    const auto chosen = instances.instance(instance->currentData().toString());
    if (!chosen.isValid()) {
        hint->setText(QStringLiteral("请先选择或新建一个游戏实例，再添加模组。"));
        return;
    }
    ModDependencyTarget target;
    target.modsDirectory = chosen.modsDirectory();
    target.versionDirectory = chosen.versionDirectory.isEmpty() ? report.versionDirectory
                                                                : chosen.versionDirectory;
    target.gameVersion = chosen.gameVersion;
    // 只读实例实际使用的 Java 版本来核对模组的 java 约束；不改变实例的 Java 指定。
    QString javaExecutable = chosen.hasJavaChoice() ? chosen.javaChoice : report.javaExecutable;
    if (javaExecutable.isEmpty()) javaExecutable = chosen.javaExecutable;
    if (javaExecutable.isEmpty()) javaExecutable = lastCheckedJava;
    if (javaExecutable.isEmpty()) {
        const QFileInfo selection(java->text().trimmed());
        if (selection.isDir()) {
            javaExecutable = selection.absoluteFilePath() + "/bin/java";
#ifdef Q_OS_WIN
            javaExecutable += ".exe";
#endif
        } else if (!java->text().trimmed().isEmpty()) {
            javaExecutable = selection.absoluteFilePath();
        }
    }
    if (!javaExecutable.isEmpty()) {
        const auto runtime = inspectJava(javaExecutable);
        target.javaMajor = runtime.major;
        target.javaVersion = runtime.version;
    }
    // 首页「下载源」的当前选择同样作用于模组前置库：锁定仅 BMCLAPI 时不会静默改用 Modrinth；
    // 实例 mods 目录里已有的有效 Fabric API 仍可直接复用。
    ModDependencySetup currentSetup = modSetup;
    currentSetup.sourcePolicy = sourcePolicy();
    ModDependencyDialog dialog(currentSetup, target, chosen.name, this);
    if (dialog.exec() != QDialog::Accepted || !dialog.wasInstalled()) {
        hint->setText(QStringLiteral("已取消添加模组；实例的模组和已有文件保持原样。"));
        return;
    }
    const auto result = dialog.result();
    if (result.added == 0) {
        hint->setText(QStringLiteral("所选模组与前置库已就绪，没有需要写入的文件；实例保持不变。"));
    } else {
        hint->setText(QStringLiteral("已向实例 %1 写入 %2 个文件（下载前置库 %3 个）：%4")
                          .arg(chosen.name)
                          .arg(result.added)
                          .arg(result.downloaded)
                          .arg(result.addedFiles.join(QStringLiteral("、"))));
    }
}

void Home::chooseInstance(int index)
{
    const auto id = instance->itemData(index).toString();
    if (id.isEmpty()) {
        addModsButton->setEnabled(false);
        deleteInstance->setEnabled(false);
        return;
    }
    if (!instances.select(id)) return;
    const auto item = instances.instance(id);
    addModsButton->setEnabled(true);
    deleteInstance->setEnabled(true);
    // 改选到另一个游戏版本的实例时，填入它记录的目录与 Java 并重新做必要检查，
    // 让玩家不必先手动改游戏目录。同一版本的实例只切换存档、模组和配置。
    const auto current = game->text().trimmed().isEmpty()
        ? QString()
        : QFileInfo(QDir::fromNativeSeparators(game->text().trimmed())).absoluteFilePath();
    if (item.isValid() && current != QFileInfo(item.versionDirectory).absoluteFilePath()) {
        applyInstanceSelection(item);
        return;
    }
    hint->setText(QStringLiteral("已选择实例 %1；启动时使用它自己的存档、模组和配置。")
                      .arg(item.name));
    refreshInstanceJava();
}

QString Home::managedJavaRoot() const
{
    return installSetup.javaRoot.isEmpty() ? defaultJavaRoot() : installSetup.javaRoot;
}

QVector<JavaRuntime> Home::compatibleJavaChoices(const GameInstance &chosen,
                                                 const JavaRequirement &requirement) const
{
    // 只从本轮或上次检查通过的 Java 与启动器管理的运行时里找兼容项：这些运行时
    // 都已核对过版本与架构，不会把其他实例的设置或系统默认 Java 带进本次选择。
    return compatibleJavaRuntimes(managedJavaRoot(),
                                  {report.javaExecutable, lastCheckedJava,
                                   chosen.javaExecutable},
                                  requirement);
}

void Home::refreshInstanceJava()
{
    const auto chosen = instances.instance(instance->currentData().toString());
    if (!chosen.isValid()) {
        instanceJava->setText(QStringLiteral("实例 Java：尚未选择游戏实例"));
        instanceJava->setToolTip(QString());
        assignJava->setEnabled(false);
        followCheck->setEnabled(false);
        return;
    }
    assignJava->setEnabled(!java->text().trimmed().isEmpty());
    followCheck->setEnabled(chosen.hasJavaChoice());
    JavaRequirement requirement;
    QString error;
    const bool known = readJavaRequirement(chosen.versionDirectory, &requirement, &error);
    QStringList tip{QStringLiteral("实例：%1").arg(chosen.name),
                    QStringLiteral("版本目录：%1")
                        .arg(QDir::toNativeSeparators(chosen.versionDirectory))};
    if (known)
        tip << QStringLiteral("游戏要求 Java %1；本机架构 %2")
                   .arg(requirement.major)
                   .arg(requirement.architecture);
    else
        tip << error;
    if (chosen.hasJavaChoice()) {
        tip << QStringLiteral("指定的运行时：%1")
                   .arg(QDir::toNativeSeparators(chosen.javaChoice));
        if (known) {
            const auto verification = verifyJavaRuntime(chosen.javaChoice, requirement);
            instanceJava->setText(
                verification.ok
                    ? QStringLiteral("实例 Java：%1 · 已指定")
                          .arg(describeJavaRuntime(verification.runtime))
                    : QStringLiteral("实例 Java：指定的运行时不可用——%1")
                          .arg(verification.message));
        } else {
            instanceJava->setText(QStringLiteral("实例 Java：已指定 %1（无法核对游戏要求）")
                                      .arg(QDir::toNativeSeparators(chosen.javaChoice)));
        }
    } else {
        tip << QStringLiteral("上次使用的运行时：%1")
                   .arg(QDir::toNativeSeparators(chosen.javaExecutable));
        const auto effective = QFileInfo(chosen.javaExecutable).isFile()
            ? inspectJava(chosen.javaExecutable)
            : JavaRuntime{};
        instanceJava->setText(
            effective.isValid()
                ? QStringLiteral("实例 Java：跟随检查结果 · 上次使用 %1")
                      .arg(describeJavaRuntime(effective))
                : QStringLiteral("实例 Java：跟随检查结果"));
    }
    instanceJava->setToolTip(tip.join('\n'));
}

void Home::assignSelectedInstanceJava()
{
    cancelPendingLaunch();
    const auto chosen = instances.instance(instance->currentData().toString());
    if (!chosen.isValid()) {
        hint->setText(QStringLiteral("请先选择一个游戏实例，再为它指定 Java 运行时。"));
        return;
    }
    const auto path = java->text().trimmed();
    if (path.isEmpty()) {
        hint->setText(QStringLiteral("请先在「Java 运行时」中选择或填写一个运行时。"));
        return;
    }
    JavaRequirement requirement;
    QString error;
    if (!readJavaRequirement(chosen.versionDirectory, &requirement, &error)) {
        issues = {QStringLiteral("实例「%1」不能使用这个 Java 运行时").arg(chosen.name), error,
                  QStringLiteral("实例设置保持不变；可以先完成一次文件检查，"
                                 "或在「Java 运行时」中选择匹配的运行时后重试。")};
        details->show();
        setBadge(QStringLiteral("需要处理"), true);
        title->setText("无法核对 Java 运行时要求");
        hint->setText(elideLine(error));
        refreshInstanceJava();
        return;
    }
    const auto verification = verifyJavaRuntime(path, requirement);
    if (!verification.ok) {
        // 先说明具体问题，再直接给出兼容运行时；玩家取消选择时才回到详情。
        const auto choices = compatibleJavaChoices(chosen, requirement);
        if (!choices.isEmpty()) {
            QStringList items;
            for (const auto &choice : choices) {
                items << QStringLiteral("%1 — %2").arg(
                    describeJavaRuntime(choice),
                    QDir::toNativeSeparators(choice.executable));
            }
            bool accepted = false;
            const auto picked = QInputDialog::getItem(
                this, "选择兼容的 Java 运行时",
                QStringLiteral("不能用这个 Java：%1\n\n可以改用以下兼容运行时，"
                               "它只会覆盖实例「%2」的指定：")
                    .arg(verification.message, chosen.name),
                items, 0, false, &accepted);
            const auto index = items.indexOf(picked);
            if (accepted && index >= 0) {
                QString choiceError;
                if (instances.designateJava(chosen.id, choices.at(index).executable,
                                            &choiceError)) {
                    refreshInstanceJava();
                    auto message = QStringLiteral("已为实例 %1 指定 %2；只影响该实例，"
                                                  "其他实例与系统默认 Java 保持不变。")
                                       .arg(chosen.name,
                                            describeJavaRuntime(choices.at(index)));
                    if (choices.at(index).architecture.isEmpty())
                        message += QStringLiteral(" 该运行时架构未核验：release 与可执行文件"
                                                  "都无法识别架构，启动前只核对了 Java 版本。");
                    hint->setText(message);
                    return;
                }
                if (!choiceError.isEmpty()) {
                    hint->setText(choiceError);
                    return;
                }
            }
        }
        showJavaProblem(chosen, verification.message, requirement, false);
        return;
    }
    if (!instances.designateJava(chosen.id, verification.runtime.executable, &error)) {
        hint->setText(error.isEmpty() ? QStringLiteral("无法为实例指定 Java 运行时") : error);
        return;
    }
    refreshInstanceJava();
    auto message = QStringLiteral("已为实例 %1 指定 %2；只影响该实例，"
                                  "其他实例与系统默认 Java 保持不变。")
                       .arg(chosen.name, describeJavaRuntime(verification.runtime));
    if (!verification.architectureVerified)
        message += QStringLiteral(" 该运行时架构未核验：release 与可执行文件都无法识别架构，"
                                  "启动前只核对了 Java 版本。");
    hint->setText(message);
}

void Home::followCheckedJava()
{
    cancelPendingLaunch();
    const auto chosen = instances.instance(instance->currentData().toString());
    if (!chosen.isValid()) return;
    QString error;
    if (!instances.clearJavaDesignation(chosen.id, &error)) {
        hint->setText(error.isEmpty() ? QStringLiteral("无法取消实例的 Java 指定") : error);
        return;
    }
    refreshInstanceJava();
    hint->setText(QStringLiteral("实例 %1 已改回跟随检查结果；其他实例与系统默认 Java 保持不变。")
                      .arg(chosen.name));
}

void Home::showJavaProblem(const GameInstance &chosen, const QString &message,
                           const JavaRequirement &requirement, bool blocked)
{
    const auto choices = compatibleJavaChoices(chosen, requirement);
    issues.clear();
    issues << (blocked
                   ? QStringLiteral("已阻止启动：实例「%1」（Minecraft %2）指定的 Java 运行时不能使用")
                         .arg(chosen.name, chosen.gameVersion)
                   : QStringLiteral("实例「%1」（Minecraft %2）不能使用这个 Java 运行时")
                         .arg(chosen.name, chosen.gameVersion));
    issues << message;
    issues << QStringLiteral("指定的运行时：%1")
                  .arg(QDir::toNativeSeparators(chosen.javaChoice));
    issues << QStringLiteral("游戏要求 Java %1；本机架构 %2")
                  .arg(requirement.major)
                  .arg(requirement.architecture);
    issues << javaChoiceLines(choices);
    issues << QStringLiteral("也可以点「跟随检查」改用本轮检查的 Java；"
                             "其他实例与系统默认 Java 保持不变。");
    details->show();
    setBadge(QStringLiteral("需要处理"), true);
    title->setText(blocked ? QStringLiteral("启动前发现 Java 运行时问题")
                           : QStringLiteral("Java 运行时不能用于这个实例"));
    // 启动前的问题原因不截断：玩家需要看清是版本、架构还是运行时缺失。
    hint->setText((blocked ? QStringLiteral("已阻止启动：") : QString())
                  + message + QStringLiteral("；可用选择见详情。"));
    description->setText(QStringLiteral("实例「%1」的原有设置保持不变，其他实例与系统默认 Java 不受影响。")
                             .arg(chosen.name));
    refreshInstanceJava();
}

bool Home::blockLaunchForInstanceJava(const GameInstance &chosen)
{
    // 玩家明确指定的 Java 优先：不可用时阻止启动并说明具体原因，不静默改用其他运行时。
    JavaRequirement requirement;
    QString error;
    if (!readJavaRequirement(chosen.versionDirectory, &requirement, &error)) {
        issues = {QStringLiteral("实例「%1」指定的 Java 运行时无法核对").arg(chosen.name), error,
                  QStringLiteral("指定的运行时：%1")
                      .arg(QDir::toNativeSeparators(chosen.javaChoice)),
                  QStringLiteral("可以点「跟随检查」改用本轮检查的 Java，"
                                 "或先完成一次文件检查后再指定。")};
        details->show();
        setBadge(QStringLiteral("需要处理"), true);
        title->setText("启动前无法核对 Java 运行时");
        hint->setText(QStringLiteral("已阻止启动：") + error);
        description->setText(QStringLiteral("实例「%1」的设置保持不变，其他实例与系统默认 Java 不受影响。")
                                 .arg(chosen.name));
        refreshInstanceJava();
        return true;
    }
    const auto verification = verifyJavaRuntime(chosen.javaChoice, requirement);
    if (verification.ok) return false;
    showJavaProblem(chosen, verification.message, requirement, true);
    return true;
}

void Home::deleteSelectedInstance()
{
    cancelPendingLaunch();
    const auto current = instances.selected();
    if (!current.isValid()) return;
    const auto answer = QMessageBox::question(
        this, "删除游戏实例",
        QStringLiteral("删除实例「%1」？只会删除它自己的存档、模组和配置；共享的游戏文件和 Java 保留。")
            .arg(current.name),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) return;
    QString error;
    if (!instances.remove(current.id, &error)) {
        hint->setText(error.isEmpty() ? QStringLiteral("无法删除游戏实例") : error);
        return;
    }
    populateInstances();
    // 刚删除的实例不能靠「启动游戏」被静默重建：先禁用启动，等玩家明确新建或重新检查。
    launch->setEnabled(false);
    hint->setText(QStringLiteral("已删除实例 %1；共享的游戏资源与其他实例保持原样。"
                                 "要重新开始，请新建实例或重新检查当前游戏版本。")
                      .arg(current.name));
}

bool Home::ensureInstance()
{
    const auto id = instance->currentData().toString();
    const auto current = instances.instance(id);
    if (current.isValid()) {
        // 选中的实例属于另一个游戏版本：说明原因，由玩家重新选择或新建实例，不静默替换。
        // 记录的游戏版本目录已被删除时，这个实例无法再启动，改按当前检查的版本建立实例。
        if (current.versionDirectory != report.versionDirectory
            && QFileInfo(current.versionDirectory).isDir()) {
            hint->setText(QStringLiteral("所选实例「%1」属于游戏版本 %2，与当前检查的 %3 不同；"
                                         "请重新选择实例，或为当前版本新建实例。")
                              .arg(current.name, current.gameVersion, report.version));
            return false;
        }
        if (current.versionDirectory == report.versionDirectory) {
            if (!instances.hasSelection() || instances.selected().id != current.id)
                instances.select(current.id);
            return true;
        }
    }
    // 当前游戏版本还没有实例：沿用工单 02 的行为，用检查结果自动建立默认实例。
    QString error;
    const auto created = instances.create(
        {report.versionDirectory, instanceName(), report.javaExecutable}, &error);
    if (!created.isValid()) {
        hint->setText(error.isEmpty() ? QStringLiteral("无法准备游戏实例") : error);
        return false;
    }
    populateInstances();
    const int index = instance->findData(created.id);
    if (index >= 0) instance->setCurrentIndex(index);
    return true;
}

QString Home::instanceName() const
{
    if (report.loaderVersion.isEmpty()) return report.version;
    // 同一游戏版本可能存在原版与加载器两套实例：默认名称标出加载器，避免混淆。
    return QStringLiteral("%1 %2 %3").arg(report.version, report.loaderName,
                                          report.loaderVersion);
}

void Home::selectInstanceForVersion(const QString &versionDirectory)
{
    const auto current = instances.instance(instance->currentData().toString());
    if (current.isValid() && current.versionDirectory == versionDirectory) return;
    for (const auto &saved : instances.instances()) {
        if (saved.versionDirectory != versionDirectory) continue;
        if (!instances.select(saved.id)) return;
        populateInstances();
        return;
    }
}

void Home::populateAccounts(const QString &selection)
{
    const QSignalBlocker block(account);
    account->clear();
    int chosen = -1;
    // 已登录的微软账号列在离线账号之前，选择项用 "msa:" 前缀区分；
    // 在线身份保存在加密凭据库中，与 accounts.json 的离线账号分开管理。
    const bool showMicrosoft = microsoftIdentity.isValid()
        || (microsoftNeedsRelogin && !microsoftAccounts.isEmpty());
    if (showMicrosoft) {
        if (microsoftIdentity.isValid() && microsoftAccounts.isEmpty()) {
            // 会话级登录（未启用持久化，例如自动化测试）：仍把当前在线身份显示出来。
            const auto key = microsoftAccountKey(microsoftIdentity.uuid);
            account->addItem(QStringLiteral("%1（微软账号）").arg(microsoftIdentity.name), key);
            if (key == selection) chosen = 0;
        } else {
            for (const auto &saved : microsoftAccounts) {
                const auto key = microsoftAccountKey(saved.key);
                const bool needsRelogin = microsoftNeedsRelogin && saved.key == selectedMicrosoftKey;
                account->addItem(needsRelogin
                                     ? QStringLiteral("%1（微软账号·需重新登录）").arg(saved.name)
                                     : QStringLiteral("%1（微软账号）").arg(saved.name),
                                 key);
                if (key == selection) chosen = account->count() - 1;
            }
        }
        if (chosen < 0 && !microsoftAccounts.isEmpty()) {
            chosen = 0;
            if (microsoftNeedsRelogin)
                selectedMicrosoftKey = account->itemData(chosen).toString().mid(4);
        }
    }
    const auto saved = accounts.accounts();
    for (int index = 0; index < saved.size(); ++index) {
        const auto &item = saved.at(index);
        account->addItem(item.name, item.uuid);
        if (item.uuid == selection) chosen = account->count() - 1;
    }
    account->setCurrentIndex(chosen);
    if (chosen < 0) {
        updateIdentityEditing();
        return;
    }
    if (account->itemData(chosen).toString().startsWith(QStringLiteral("msa:"))) {
        microsoftChosen = true;
        QString displayName = microsoftIdentity.name;
        if (displayName.isEmpty()) {
            const auto key = account->itemData(chosen).toString().mid(4);
            for (const auto &saved : microsoftAccounts) {
                if (saved.key == key) { displayName = saved.name; break; }
            }
        }
        player->setText(displayName);
    } else {
        microsoftChosen = false;
        microsoftNeedsRelogin = false;
        player->setText(account->itemText(chosen));
    }
    updateIdentityEditing();
}

void Home::chooseAccount(int index)
{
    if (index < 0) return;
    cancelPendingLaunch();
    const auto key = account->itemData(index).toString();
    if (key.startsWith(QStringLiteral("msa:"))) {
        if (microsoftAccounts.isEmpty() && microsoftIdentity.isValid()
            && key == microsoftAccountKey(microsoftIdentity.uuid)) {
            microsoftChosen = true;
            microsoftNeedsRelogin = false;
            player->setText(microsoftIdentity.name);
            updateIdentityEditing();
            hint->setText(elideLine(QStringLiteral(
                "已切换到微软账号 %1；将以这个在线身份启动游戏。").arg(microsoftIdentity.name)));
            return;
        }
        const auto uuid = key.mid(4);
        const StoredMicrosoftAccount *chosenAccount = nullptr;
        for (const auto &saved : microsoftAccounts) {
            if (saved.key == uuid) {
                chosenAccount = &saved;
                break;
            }
        }
        if (!chosenAccount) return;
        if (microsoftIdentity.uuid != uuid) {
            // 只有当前会话已刷新的身份能直接切换；其他已保存账号需要静默刷新。
            microsoftIdentity = MicrosoftIdentity{};
            microsoftIdentity.name = chosenAccount->name;
            microsoftIdentity.uuid = chosenAccount->uuid;
            microsoftIdentity.xuid = chosenAccount->xuid;
            microsoftIdentity.refreshToken = chosenAccount->refreshToken;
            if (microsoftSetup.enableCredentialPersistence && !chosenAccount->refreshToken.isEmpty()) {
                selectedMicrosoftKey = uuid;
                saveCredentialSelection();
                const auto auth = microsoftAuth;
                const auto token = chosenAccount->refreshToken;
                refreshWatcher.setFuture(
                    QtConcurrent::run(taskPool, [auth, token] { return auth->refresh(token); }));
                registerTask(QStringLiteral("auth-refresh"), QStringLiteral("auth"), QStringLiteral("微软登录"), [this] {
                    if (microsoftAuth) microsoftAuth->cancel();
                });
                return;
            }
        }
        selectedMicrosoftKey = uuid;
        saveCredentialSelection();
        microsoftChosen = true;
        microsoftNeedsRelogin = false;
        player->setText(microsoftIdentity.name);
        updateIdentityEditing();
        hint->setText(elideLine(QStringLiteral(
            "已切换到微软账号 %1；将以这个在线身份启动游戏。").arg(microsoftIdentity.name)));
        return;
    }
    if (key.isEmpty() || !accounts.select(key)) return;
    microsoftChosen = false;
    microsoftNeedsRelogin = false;
    updateIdentityEditing();
    for (const auto &saved : accounts.accounts()) {
        if (saved.uuid != key) continue;
        player->setText(saved.name);
        hint->setText(QStringLiteral("已切换到离线账号 %1；重启后会继续使用它。").arg(saved.name));
        break;
    }
}

void Home::savePlayer()
{
    cancelPendingLaunch();
    if (microsoftChosen && microsoftIdentity.isValid()) {
        hint->setText(QStringLiteral(
            "当前使用微软账号身份；要保存离线玩家名，请先切换到离线账号。"));
        return;
    }
    QString error;
    const auto saved = accounts.add(player->text(), &error);
    if (!saved.isValid()) {
        hint->setText(error.isEmpty() ? QStringLiteral("无法保存这个离线账号") : error);
        return;
    }
    accounts.select(saved.uuid);
    populateAccounts(saved.uuid);
    hint->setText(QStringLiteral("已保存离线账号 %1；重启后会继续使用它。").arg(saved.name));
}

void Home::launchGame()
{
    if (launcher.running()) {
        launcher.stop();
        return;
    }
    if (launchPreparing) return;  // 重复点击：同一次启动准备只允许一个在途任务
    if (!report.ready()) return;
    const bool online = microsoftChosen;
    if (online && !microsoftIdentity.isValid()) {
        hint->setText(QStringLiteral("当前选中的微软身份不可用；请重新登录或改选离线账号。"));
        return;
    }
    const auto playerName = online ? microsoftIdentity.name : player->text().trimmed();
    if (playerName.isEmpty()) {
        hint->setText(QStringLiteral("请先填写或选择离线玩家名"));
        return;
    }
    if (!ensureInstance()) return;
    const auto chosen = instances.selected();
    if (!chosen.isValid()) {
        hint->setText(QStringLiteral("请先选择一个游戏实例"));
        return;
    }
    // 玩家为该实例指定的运行时优先；缺失、版本不符或架构不符时在启动前说明并阻止启动。
    if (chosen.hasJavaChoice() && blockLaunchForInstanceJava(chosen)) return;
    // 使用所选实例的 Java；没有指定或指定可用时沿用它的记录，实例没有可用记录时
    // 回落到本轮检查的 Java 并写回实例。
    auto javaRuntime = chosen.hasJavaChoice() ? chosen.javaChoice : chosen.javaExecutable;
    if (chosen.hasJavaChoice()) {
        QString error;
        if (chosen.javaExecutable != javaRuntime
            && !instances.rememberJava(chosen.id, javaRuntime, &error) && !error.isEmpty())
            hint->setText(error);
    } else if (javaRuntime.isEmpty() || !QFileInfo(javaRuntime).isFile()) {
        javaRuntime = report.javaExecutable;
        QString error;
        if (!instances.rememberJava(chosen.id, javaRuntime, &error) && !error.isEmpty())
            hint->setText(error);
    }
    // 记住这次使用的离线身份：重启后首页恢复同一个离线账号。
    // 玩家名无法保存（例如包含空白）时仍按输入启动，与工单 02 的启动行为一致。
    // 在线身份只用于本次会话，不写入账号文件；登录失败也绝不会落到这里自动改选离线身份。
    if (!online) {
        if (const auto saved = accounts.remember(playerName); saved.isValid())
            populateAccounts(saved.uuid);
    }
    launch->setEnabled(false);
    check->setEnabled(false);
    // 版本目录以本轮检查结果为准：ensureInstance 已保证实例属于这个版本。
    LaunchRequest request;
    request.versionDirectory = report.versionDirectory;
    request.javaExecutable = javaRuntime;
    request.username = playerName;
    request.instanceDirectory = chosen.directory;
    if (online) {
        request.uuid = microsoftIdentity.uuid;
        request.accessToken = microsoftIdentity.accessToken;
        request.userType = QStringLiteral("msa");
        request.xuid = microsoftIdentity.xuid;
        request.clientId = microsoftSetup.config.clientId;
    }
    // 启动准备只把值快照交给后台线程：工作线程不访问 Home、控件或 GameLauncher。
    // 版本解析、架构核对与原生库解压都不再占用界面线程，点击后立即可重绘与操作。
    const auto epoch = ++launchEpoch;
    launchRequestEpoch = epoch;
    launchPreparing = true;
    auto token = std::make_shared<LaunchCancellation>();
    launchCancel = token;
    const auto prepare = launchPrepare;
    launcher.beginPreparation();
    launchWatcher.setFuture(QtConcurrent::run(taskPool, [request, token, prepare] {
        if (prepare) return prepare(request, token);
        return prepareLaunch(request, RuntimeEnvironment::detected(), token);
    }));
    // 启动准备可取消：关闭/退出取消回调让 token 置位，准备任务在步骤之间自行放弃并清理暂存目录。
    registerTask(QStringLiteral("launch"), QStringLiteral("launch"), QStringLiteral("启动准备"), [this] {
        cancelPendingLaunch();
    });
}

// 启动准备在后台结束：只有仍属于当前请求且未被取消的结果才会启动进程。
// 被改选、取消或窗口关闭后的结果直接丢弃，不创建进程也不触碰已销毁的界面。
void Home::launchPreparationFinished()
{
    if (shuttingDown) return;
    unregisterTask(QStringLiteral("launch"));
    const auto preparation = launchWatcher.result();
    const bool current = launchPreparing && launchEpoch == launchRequestEpoch && launchCancel
        && !launchCancel->isCancelled() && !preparation.cancelled;
    launchPreparing = false;
    launchCancel.reset();
    if (!current) {
        // 准备因改选身份/版本或取消而作废：若当前检查仍然就绪，恢复通过状态；
        // 若检查已因改选重置，保留「等待检查」等现有状态，不覆盖玩家看到的提示。
        if (report.ready()) {
            setBadge(QStringLiteral("文件检查通过"), false);
            title->setText(QStringLiteral("本地文件检查通过"));
        }
        refreshLaunchAvailability();
        return;
    }
    // 成功：在拥有 QProcess 的线程异步启动；失败：通过 phaseChanged(Failed) 进入
    // 与普通启动失败相同的诊断与窗口路径，之后仍可重新发起启动。
    launcher.startPrepared(preparation);
}

// 让在途的启动准备失效：工作线程只持有值快照与共享取消令牌，会在步骤之间检查并
// 清理暂存目录。launchPreparing 保持到完成回调，避免两个准备并发操作同一实例目录。
void Home::cancelPendingLaunch()
{
    if (!launchPreparing) return;
    ++launchEpoch;
    if (launchCancel) launchCancel->cancel();
    if (!shuttingDown && hint && !launcher.running())
        hint->setText(QStringLiteral("选择或身份已变化，已取消刚才的启动准备。"));
}

// 启动准备被取消/丢弃后恢复界面可用状态；游戏进程运行中或仍在准备时保持禁用。
void Home::refreshLaunchAvailability()
{
    if (shuttingDown) return;
    if (launcher.running() || launchPreparing) return;
    check->setEnabled(true);
    launch->setEnabled(report.ready() && !microsoftPending);
}

void Home::showPhase(LaunchPhase phase, const QString &detail)
{
    switch (phase) {
    case LaunchPhase::Preparing:
        setBadge(QStringLiteral("准备启动"), false);
        title->setText("正在准备启动");
        hint->setText(elideLine(detail));
        // 只有创建 Java 进程后才有窗口决策；准备阶段不改变窗口。
        break;
    case LaunchPhase::Starting:
        setBadge(QStringLiteral("启动中"), false);
        title->setText("游戏正在启动");
        hint->setText(elideLine(detail));
        // 仅创建了 Java 进程：三种偏好都保留可操作窗口。
        windowPolicy.launchStarting();
        break;
    case LaunchPhase::Running:
        setBadge(QStringLiteral("游戏运行中"), false);
        title->setText("游戏已启动");
        hint->setText(runningHint());
        // 取得游戏已开始运行的可信信号后才执行窗口动作。
        windowPolicy.launchSucceeded();
        break;
    case LaunchPhase::Failed: {
        // 启动成功前失败（含提前退出）：保留可操作窗口，显示原因、恢复建议和脱敏日志。
        const auto reason = redactSecrets(detail);
        const auto suggestion = recoverySuggestion(reason);
        const auto excerpt = launcher.logExcerpt();
        failureReport = QStringList{
            QStringLiteral("原因：") + reason,
            QStringLiteral("恢复建议：") + suggestion,
            QStringLiteral("日志：") + (excerpt.isEmpty() ? QStringLiteral("（游戏没有输出）") : excerpt),
        };
        if (!launcher.logPath().isEmpty())
            failureReport << QStringLiteral("日志文件：") + launcher.logPath();
        issues = failureReport;
        details->show();
        copyReport->show();
        setBadge(QStringLiteral("启动失败"), true);
        title->setText("启动失败");
        hint->setText(elideLine(reason.section('\n', 0, 0)));
        description->setText(QStringLiteral("恢复建议：") + suggestion);
        launch->setEnabled(report.ready() && !launchPreparing && !microsoftPending);
        check->setEnabled(true);
        windowPolicy.launchFailed();
        break;
    }
    case LaunchPhase::Exited:
        setBadge(QStringLiteral("游戏已退出"), false);
        title->setText("游戏已退出");
        hint->setText(elideLine(detail));
        launch->setEnabled(report.ready() && !launchPreparing && !microsoftPending);
        check->setEnabled(true);
        // 游戏正常结束或崩溃：隐藏模式在这里恢复窗口。
        windowPolicy.gameEnded();
        break;
    }
}
