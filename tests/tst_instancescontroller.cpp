#include "instancescontroller.h"
#include "catalog.h"
#include "i18n.h"
#include "checksettings.h"
#include "diagnostics.h"
#include "instances.h"
#include "onboarding.h"
#include "windowpolicy.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QPromise>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QVector>
#include <atomic>
#include <memory>

namespace {

QString native(const QString &path) { return QDir::toNativeSeparators(path); }

class Sample {
public:
    QTemporaryDir temp;
    QString game = temp.filePath("game");
    QString version = game + "/versions/1.20.1";
    QString java = temp.filePath("jdk");
    QString cache = temp.filePath("catalog");

    Sample()
    {
        put(version + "/1.20.1.json", QByteArray(R"({"id":"1.20.1","mainClass":"net.minecraft.client.main.Main",)"
            R"("arguments":{"game":["--version","--username","${auth_player_name}",)"
            R"("--gameDir","${game_directory}","--uuid","${auth_uuid}",)"
            R"("--accessToken","${auth_access_token}","--userType","${user_type}",)"
            R"("--xuid","${auth_xuid}","--clientId","${clientid}"],"jvm":["-cp"]},)"
            R"("javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},)"
            R"("libraries":[{"downloads":{"artifact":{"path":"core.jar","size":3}}}],)"
            R"("assetIndex":{"id":"5"}})"));
        put(game + "/libraries/core.jar", "lib");
        put(game + "/assets/indexes/5.json", QByteArray(R"({"objects":{"a.ogg":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})"));
        put(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        put(java + "/bin/java", "inert");
        QFile::setPermissions(java + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        put(java + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
    }

    void complete() { put(version + "/1.20.1.jar", "abc"); }

    // 假 Java：记录收到的游戏参数，输出运行信号后停留一会儿再退出。
    void scriptJava(const QString &capture, int sleepSeconds = 2)
    {
        QDir().mkpath(capture);
        QFile::remove(java + "/bin/java");
        put(java + "/bin/java", "#!/bin/sh\nprintf '%s\\n' \"$@\" > \""
            + capture.toUtf8() + "/args.txt\"\nprintf 'Setting user: captured\\n'\n"
            "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
            "sleep " + QByteArray::number(sleepSeconds) + "\n");
        QFile::setPermissions(java + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    }

    void scriptJavaBody(const QByteArray &body)
    {
        QFile::remove(java + "/bin/java");
        put(java + "/bin/java", "#!/bin/sh\n" + body);
        QFile::setPermissions(java + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
    }

    void put(const QString &path, const QByteArray &bytes)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("sample file could not be written");
    }
};

QString capturedArgument(const QString &capture, const QString &option)
{
    QFile file(capture + "/args.txt");
    if (!file.open(QIODevice::ReadOnly)) return {};
    // 保留空参数：离线启动时 --xuid/--clientId 等是空字符串，参数之间不能丢空行。
    auto args = QString::fromUtf8(file.readAll()).split('\n');
    if (!args.isEmpty() && args.last().isEmpty()) args.removeLast();
    const int index = args.indexOf(option);
    return index < 0 ? QString() : args.value(index + 1);
}

// 隔离应用数据目录（checks.json 等全局检查开关），测试结束恢复环境，不碰真实用户配置。
struct TempEnvHome {
    QTemporaryDir dir;
    QByteArray oldHome;
    QByteArray oldXdg;
    bool hadHome = false;
    bool hadXdg = false;
    TempEnvHome()
    {
        hadHome = qEnvironmentVariableIsSet("HOME");
        hadXdg = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        oldHome = qgetenv("HOME");
        oldXdg = qgetenv("XDG_DATA_HOME");
        qputenv("HOME", dir.path().toUtf8());
        qputenv("XDG_DATA_HOME", (dir.path() + "/share").toUtf8());
    }
    ~TempEnvHome()
    {
        if (hadHome) qputenv("HOME", oldHome); else qunsetenv("HOME");
        if (hadXdg) qputenv("XDG_DATA_HOME", oldXdg); else qunsetenv("XDG_DATA_HOME");
    }
};

// 语言热切换用例结束后恢复简体中文，避免影响后续用例的中文断言。
struct RestoreChineseLanguage {
    RestoreChineseLanguage() { i18n::selectLanguage(QStringLiteral("zh_CN")); }
    ~RestoreChineseLanguage() { i18n::selectLanguage(QStringLiteral("zh_CN")); }
};

InstancesControllerOptions optionsFor(const Sample &sample, const QString &instancesFile)
{
    InstancesControllerOptions options;
    options.instancesFile = instancesFile;
    options.instancesRoot = sample.temp.filePath("instances");
    options.javaPath = sample.java;
    options.readOnboardingJava = false;
    options.autoCheckOnRestore = true;
    return options;
}

// 返回一个可手动完成的就绪检查；用于测试取消、过期与关闭时不丢弃结果。
struct DeferredCheck {
    QPromise<Readiness> promise;
    QFuture<Readiness> future;
    DeferredCheck() : future(promise.future()) { promise.start(); }
    void finish(const Readiness &readiness)
    {
        promise.addResult(readiness);
        promise.finish();
    }
};

Readiness readyReport(const Sample &sample)
{
    Readiness report;
    report.version = "1.20.1";
    report.versionDirectory = sample.version;
    report.gameRoot = sample.game;
    report.javaExecutable = sample.java + "/bin/java";
    report.javaVersion = "17.0.9";
    report.javaArchitecture = QSysInfo::currentCpuArchitecture();
    return report;
}

Readiness blockedReport(const Sample &sample, const QString &issue)
{
    Readiness report = readyReport(sample);
    report.issues << issue;
    return report;
}

QStringList intentNames(const QVector<WindowIntent> &intents)
{
    QStringList names;
    for (const auto intent : intents) {
        switch (intent) {
        case WindowIntent::Keep: names << "Keep"; break;
        case WindowIntent::Hide: names << "Hide"; break;
        case WindowIntent::Restore: names << "Restore"; break;
        case WindowIntent::Quit: names << "Quit"; break;
        }
    }
    return names;
}

// 版本清单响应放在类外：避免 raw string 中的花括号干扰 moc 的词法分析。
const QByteArray manifestJson = QByteArray("{\"latest\":{\"release\":\"1.21.4\",\"snapshot\":\"25w01a\"},\"versions\":[")
    + "{\"id\":\"1.21.4\",\"type\":\"release\",\"url\":\"https://example.invalid/1.21.4.json\","
    + "\"releaseTime\":\"2024-12-03T10:00:00+00:00\",\"sha1\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}]}";

} // namespace

class InstancesControllerTests : public QObject {
    Q_OBJECT

private slots:
    // 空态：没有游戏目录/Java、缺客户端时不能启动，状态说明清楚。
    void emptyStateAndMissingClient()
    {
        Sample sample;
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        QCOMPARE(controller.instanceCount(), 0);
        QVERIFY(!controller.hasInstances());
        QCOMPARE(controller.currentInstanceIndex(), -1);
        QVERIFY(!controller.ready());
        QVERIFY(!controller.canLaunch());
        QCOMPARE(controller.badgeText(), QString("等待检查"));
        QVERIFY(controller.statusText().contains("检查不会修改文件"));
        QVERIFY(controller.identitySummary().contains("Player"));

        // 没有游戏目录：不发起检查，提示先选择游戏目录。
        controller.startCheck();
        QVERIFY2(controller.statusText().contains("游戏目录"), qPrintable(controller.statusText()));
        QVERIFY(!controller.checking());

        // 缺客户端 JAR：检查给出问题与需处理徽标，不能启动。
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.checking(), 5000);
        QVERIFY(!controller.ready());
        QCOMPARE(controller.badgeText(), QString("需要处理"));
        QVERIFY(controller.hasIssues());
        QVERIFY2(controller.issues().join('\n').contains("1.20.1.jar"), qPrintable(controller.issues().join('\n')));
        QVERIFY(!controller.canLaunch());
        QVERIFY(controller.canCheck());

        // 启动按钮不可用时不静默创建实例；直接调用也给出说明且不建实例。
        QVERIFY(!controller.launch());
        QVERIFY(!QFileInfo(QDir(sample.temp.filePath("instances")).filePath("instances.json")).exists());

        // 补齐客户端后重新检查：就绪并允许启动。
        sample.complete();
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QCOMPARE(controller.badgeText(), QString("文件检查通过"));
        QCOMPARE(controller.reportVersion(), QString("1.20.1"));
        QCOMPARE(controller.reportLoaderText(), QString("原版"));
        QCOMPARE(controller.reportJava(), QString("17.0.9"));
        QVERIFY(!controller.reportArchitecture().isEmpty());
        QVERIFY(controller.reportSummary().contains("Minecraft 1.20.1"));
        QVERIFY(controller.reportSummary().contains("Java 17.0.9"));
        QVERIFY(controller.canLaunch());
        QVERIFY(controller.issues().isEmpty());
        QVERIFY(controller.statusText().contains("兼容性待实际验证"));
    }

    // 检查中取消、改选后丢弃过期结果、关闭时取消；目录多版本交给玩家选择。
    void checkingCancelStaleAndCloseDuringCheck()
    {
        Sample sample;
        auto deferred = std::make_shared<DeferredCheck>();
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        controller.setReadinessCheck([deferred](const QString &, const QString &) { return deferred->future; });
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QVERIFY(controller.checking());
        QVERIFY(controller.checkLocked());
        QVERIFY(!controller.canLaunch());
        QVERIFY(!controller.canCheck());

        // 检查中再次触发 = 取消检查；迟到结果不覆盖，界面回到等待检查。
        controller.startCheck();
        QVERIFY(!controller.checking());
        QCOMPARE(controller.badgeText(), QString("等待检查"));
        QVERIFY2(controller.statusText().contains("已取消"), qPrintable(controller.statusText()));
        deferred->finish(readyReport(sample));
        QTest::qWait(80);
        QVERIFY(!controller.ready());
        QCOMPARE(controller.badgeText(), QString("等待检查"));
        QCOMPARE(controller.reportVersion(), QString());

        // 自动检查（切换实例/恢复）期间改动路径：过期结果被丢弃。
        auto second = std::make_shared<DeferredCheck>();
        controller.setReadinessCheck([second](const QString &, const QString &) { return second->future; });
        // 进入自动检查：选择实例时 gamePath 为空会触发自动检查；这里直接改路径模拟选择变化。
        controller.setGamePath("");
        controller.setGamePath(sample.version);
        controller.startCheck();
        QVERIFY(controller.checking());
        controller.setGamePath(sample.game); // 选择变化：旧结果作废
        second->finish(readyReport(sample));
        QTRY_VERIFY_WITH_TIMEOUT(!controller.checking(), 5000);
        QVERIFY2(!controller.ready(), "过期检查结果不应覆盖新的选择");
        QCOMPARE(controller.reportVersion(), QString());
        QCOMPARE(controller.badgeText(), QString("等待检查"));

        // 目录里有多个版本：列出可选版本，不擅自挑一个。
        Sample multi;
        multi.put(multi.game + "/versions/1.20.1/1.20.1.json", R"({"id":"1.20.1"})");
        multi.put(multi.game + "/versions/1.21/1.21.json", R"({"id":"1.21"})");
        auto third = std::make_shared<DeferredCheck>();
        InstancesController chooser(optionsFor(multi, multi.temp.filePath("instances.json")));
        chooser.setReadinessCheck([third](const QString &, const QString &) { return third->future; });
        chooser.setGamePath(multi.game);
        chooser.startCheck();
        Readiness multiple;
        multiple.issues << "包含多个版本，请选择一个版本文件夹，例如 1.20.1";
        multiple.versionChoices = {multi.version, multi.game + "/versions/1.21"};
        third->finish(multiple);
        QTRY_VERIFY_WITH_TIMEOUT(!chooser.checking(), 5000);
        QCOMPARE(chooser.versionChoices().size(), 2);
        QCOMPARE(chooser.badgeText(), QString("需要选择版本"));
        QVERIFY(!chooser.ready());
        QVERIFY(chooser.versionChoiceAt(0).endsWith("1.20.1"));

        // 关闭/析构时仍在检查：不写已销毁对象、不崩溃。
        auto fourth = std::make_shared<DeferredCheck>();
        {
            InstancesController closing(optionsFor(sample, sample.temp.filePath("closing.json")));
            closing.setReadinessCheck([fourth](const QString &, const QString &) { return fourth->future; });
            closing.setGamePath(sample.version);
            closing.startCheck();
            QVERIFY(closing.checking());
        }
        fourth->finish(readyReport(sample));
        QTest::qWait(80);
    }

    // 就绪后启动：离线身份（username=玩家名，其余为空）与 Keep 窗口意图；游戏退出后恢复可启动。
    void readyLaunchKeepsWindowAndUsesOfflineIdentity()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        QVector<WindowIntent> intents;
        controller.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
        controller.setIdentityProvider([] {
            LaunchIdentity identity;
            identity.username = "Steve";
            identity.online = false;
            return identity;
        });
        QCOMPARE(controller.identitySummary(), QString("离线玩家 Steve"));
        QVERIFY(!controller.identityOnline());

        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QSignalSpy phases(&controller, &InstancesController::launchPhaseObserved);
        QVERIFY(controller.launch());

        // 启动成功前只有 Keep：Starting 阶段不会隐藏或退出。
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.running());
        QVERIFY(!controller.canLaunch());
        QVERIFY(intents.contains(WindowIntent::Keep));
        QVERIFY(!intents.contains(WindowIntent::Hide));
        QVERIFY(!intents.contains(WindowIntent::Quit));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 5000);
        QCOMPARE(capturedArgument(capture, "--username"), QString("Steve"));
        // 离线身份：uuid 由玩家名推导，accessToken 为占位 "0"，没有在线凭据。
        QCOMPARE(capturedArgument(capture, "--uuid"), offlineUuid("Steve"));
        QCOMPARE(capturedArgument(capture, "--accessToken"), QString("0"));
        QVERIFY(capturedArgument(capture, "--xuid").isEmpty());
        QVERIFY(capturedArgument(capture, "--clientId").isEmpty());
        // 没有实例时按检查结果自动建立默认实例，游戏拿到它的可写目录。
        InstanceStore reloaded(sample.temp.filePath("instances.json"), sample.temp.filePath("instances"));
        QCOMPARE(reloaded.instances().size(), 1);
        const auto created = reloaded.instances().first();
        QCOMPARE(created.name, QString("1.20.1"));
        QCOMPARE(capturedArgument(capture, "--gameDir"), created.directory);
        QCOMPARE(controller.currentInstanceId(), created.id);
        QVERIFY(!controller.canLaunch());

        // 游戏结束：Keep 模式保持窗口；回到可再次启动。
        QSignalSpy ended(&controller, &InstancesController::gameEnded);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() >= 1, 5000);
        QCOMPARE(intentNames(intents), (QStringList{"Keep", "Keep", "Keep"}));
        QCOMPARE(controller.badgeText(), QString("游戏已退出"));
        QVERIFY(!controller.running());
        QVERIFY(controller.canLaunch());
        QCOMPARE(controller.launchCount(), 1);
        QVERIFY(phases.count() >= 4);
    }

    // 隐藏模式：只在游戏开始运行后隐藏，结束/停止后恢复；完全退出模式：成功后 Quit 并 detach 游戏。
    void windowPolicyHideRestoresAndQuitDetaches()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        // HideUntilExit：Starting Keep → Running Hide → 停止后 Exited Restore。
        {
            Sample sample;
            sample.complete();
            const auto capture = sample.temp.filePath("capture");
            sample.scriptJava(capture, 5);
            const auto windowFile = sample.temp.filePath("window.json");
            WindowSettings writer(windowFile);
            QVERIFY(writer.save(WindowPreference::HideUntilExit));
            auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
            options.windowSettingsFile = windowFile;
            InstancesController controller(options);
            QCOMPARE(controller.windowPreference(), int(WindowPreference::HideUntilExit));
            QVERIFY(controller.windowPreferenceText().contains("隐藏"));
            QVector<WindowIntent> intents;
            controller.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
            controller.setGamePath(sample.version);
            controller.setJavaPath(sample.java);
            controller.startCheck();
            QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
            QVERIFY(controller.launch());
            // Running 阶段才隐藏：Starting 只有 Keep，Running 才 Hide。
            QTRY_VERIFY_WITH_TIMEOUT(intents.contains(WindowIntent::Hide), 8000);
            QCOMPARE(intentNames(intents), (QStringList{"Keep", "Hide"}));
            QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
            QVERIFY(controller.running());
            QVERIFY(!controller.canLaunch());

            // 游戏结束（正常退出）：Exited 后恢复窗口。
            QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
            QCOMPARE(intentNames(intents), (QStringList{"Keep", "Hide", "Restore"}));
            QVERIFY(!controller.running());
            QVERIFY(controller.canLaunch());
            // 重新加载窗口偏好：改回保持原样后提示随之更新。
            QVERIFY(WindowSettings(windowFile).save(WindowPreference::Keep));
            controller.reloadWindowPreference();
            QCOMPARE(controller.windowPreference(), int(WindowPreference::Keep));
            QVERIFY(controller.windowPreferenceHint().contains("保持原样"));
        }

        // QuitOnSuccess：只在 Running 后发 Quit；先 detach 游戏，启动器退出不结束它。
        {
            Sample sample;
            sample.complete();
            const auto capture = sample.temp.filePath("capture");
            sample.scriptJava(capture, 2);
            const auto windowFile = sample.temp.filePath("window.json");
            WindowSettings writer(windowFile);
            QVERIFY(writer.save(WindowPreference::QuitOnSuccess));
            auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
            options.windowSettingsFile = windowFile;
            InstancesController controller(options);
            QVector<WindowIntent> intents;
            controller.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
            controller.setGamePath(sample.version);
            controller.setJavaPath(sample.java);
            controller.startCheck();
            QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
            QVERIFY(controller.launch());
            QTRY_VERIFY_WITH_TIMEOUT(intents.contains(WindowIntent::Quit), 8000);
            QCOMPARE(intentNames(intents), (QStringList{"Keep", "Quit"}));
            // Quit 意图前已把游戏交给系统：控制器不再持有进程，游戏仍在运行。
            QVERIFY(!controller.running());
            QVERIFY(!controller.gameRunning());
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 5000);
            QVERIFY(controller.launchState() != "failed");
        }
    }

    // 启动成功前失败（含提前退出）：三种窗口偏好都保持可操作窗口（Keep），诊断脱敏且不含令牌。
    void failedLaunchKeepsWindowWithRedactedDiagnostics()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        const QStringList secrets{"fictional-token-one", "fictional-token-two", "fictional-credential-six"};
        const QVector<WindowPreference> modes{WindowPreference::Keep, WindowPreference::HideUntilExit,
                                              WindowPreference::QuitOnSuccess};
        for (const auto mode : modes) {
            Sample sample;
            sample.complete();
            sample.scriptJavaBody(
                "printf 'Preparing Minecraft client\\n'\n"
                "printf 'accessToken=fictional-token-one\\n'\n"
                "printf 'refresh_token=fictional-token-two\\n'\n"
                "printf '%s\\n' 'passwd=fictional-credential-six'\n"
                "printf 'Error: could not find or load main class\\n'\n"
                "exit 1\n");
            const auto windowFile = sample.temp.filePath("window.json");
            WindowSettings writer(windowFile);
            QVERIFY(writer.save(mode));
            auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
            options.windowSettingsFile = windowFile;
            InstancesController controller(options);
            QVector<WindowIntent> intents;
            controller.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
            std::function<void(const QString &)> clipboard;
            QString copied;
            int copyCalls = 0;
            controller.setClipboardHandler([&](const QString &text) { copied = text; ++copyCalls; });
            controller.setGamePath(sample.version);
            controller.setJavaPath(sample.java);
            controller.startCheck();
            QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
            QVERIFY(controller.launch());
            QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("failed"), 8000);

            // 启动成功前失败：三种偏好都保留可操作窗口，不隐藏也不退出。
            QVERIFY2(!intents.contains(WindowIntent::Hide), qPrintable(intentNames(intents).join(',')));
            QVERIFY(!intents.contains(WindowIntent::Quit));
            QVERIFY(intents.contains(WindowIntent::Keep));
            QCOMPARE(controller.badgeText(), QString("启动失败"));
            QCOMPARE(controller.launchPhaseText(), QString("启动失败"));
            QVERIFY2(controller.launchFailureReason().contains("提前退出"), qPrintable(controller.launchFailureReason()));
            QVERIFY(controller.launchSuggestion().contains("恢复建议") || controller.launchSuggestion().contains("查看日志"));
            QVERIFY(controller.hasIssues());
            QVERIFY(controller.issues().join('\n').contains("恢复建议"));
            QVERIFY(controller.issues().join('\n').contains("Preparing Minecraft client"));
            QVERIFY(controller.issues().join('\n').contains("已隐藏"));
            // 失败后仍可就绪重试。
            QVERIFY(controller.canLaunch());
            // 失败时不启动进程（提前退出），不会发出游戏已启动的窗口动作。
            for (const auto &secret : secrets) {
                QVERIFY2(!controller.launchFailureReason().contains(secret), qPrintable(secret));
                QVERIFY2(!controller.launchLogExcerpt().contains(secret), qPrintable(secret));
                QVERIFY2(!controller.issues().join('\n').contains(secret), qPrintable(secret));
                QVERIFY2(!controller.diagnosticsText().contains(secret), qPrintable(secret));
            }
            QVERIFY(controller.diagnosticsText().contains("恢复建议"));
            QVERIFY(controller.diagnosticsText().contains("已隐藏"));

            // 复制诊断：使用同一份脱敏文本，不显示/不复制令牌。
            QVERIFY(controller.copyDiagnosticsToClipboard());
            QCOMPARE(copyCalls, 1);
            QCOMPARE(copied, controller.diagnosticsText());
            QVERIFY(copied.contains("已隐藏"));
            for (const auto &secret : secrets)
                QVERIFY2(!copied.contains(secret), qPrintable(secret));
            QVERIFY(controller.diagnosticsCopyStatus().contains("脱敏"));
        }
    }

    // 启动准备失败（准备阶段返回错误）：保留窗口（Keep）、显示原因与恢复建议、不创建进程。
    void failedLaunchPreparationKeepsWindow()
    {
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        controller.setLaunchPreparation([](const LaunchRequest &, const LaunchCancelToken &) {
            LaunchPreparation preparation;
            preparation.ready = false;
            preparation.error = "缺失依赖库 core.jar";
            return preparation;
        });
        QVector<WindowIntent> intents;
        controller.setWindowIntentHandler([&intents](WindowIntent intent) { intents.append(intent); });
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.launch());
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("failed"), 5000);
        QCOMPARE(intentNames(intents), (QStringList{"Keep"}));
        QVERIFY(controller.launchFailureReason().contains("缺失依赖库"));
        QVERIFY(controller.launchSuggestion().contains("补齐缺少的文件"));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QVERIFY(controller.canLaunch());
    }

    // 准备期间可取消、重复点击不发起第二次；身份变化/取消后过期准备被丢弃且不创建进程。
    void blockedPreparationCancelAndIdentityChange()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        QSemaphore entered;
        QSemaphore release;
        std::atomic<int> prepareCalls{0};
        controller.setLaunchPreparation([&](const LaunchRequest &request, const LaunchCancelToken &cancel) {
            ++prepareCalls;
            entered.release();
            release.acquire();
            return prepareLaunch(request, RuntimeEnvironment::detected(), cancel);
        });
        QString player = "Alice";
        controller.setIdentityProvider([&player] {
            LaunchIdentity identity;
            identity.username = player;
            identity.online = false;
            return identity;
        });
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);

        QVERIFY(controller.launch());
        QCOMPARE(controller.launchState(), QString("preparing"));
        QCOMPARE(controller.badgeText(), QString("准备启动"));
        QVERIFY(!controller.canLaunch());
        QVERIFY(!controller.canCheck());
        QVERIFY2(entered.tryAcquire(1, 3000), "后台启动准备没有开始");
        // 准备期间重复点击不发起第二次准备。
        QVERIFY(!controller.launch());
        QTest::qWait(30);
        QCOMPARE(prepareCalls.load(), 1);
        // 准备期间检查按钮禁用（canCheck=false），但界面仍可操作事件循环。
        QCoreApplication::processEvents();

        // 取消启动：回到 idle，等待旧准备结束后仍不创建进程。
        controller.cancelLaunch();
        QCOMPARE(controller.launchState(), QString("idle"));
        QVERIFY2(controller.statusText().contains("取消"), qPrintable(controller.statusText()));
        QVERIFY(!controller.canLaunch());
        release.release(1);
        QTRY_VERIFY_WITH_TIMEOUT(controller.canLaunch(), 5000);
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QCOMPARE(controller.badgeText(), QString("文件检查通过"));

        // 准备期间身份变化：旧的准备作废并取消，不创建进程。
        QVERIFY(controller.launch());
        QVERIFY2(entered.tryAcquire(1, 3000), "第二次启动准备没有开始");
        player = "Bob";
        controller.refreshIdentity();
        QCOMPARE(controller.identitySummary(), QString("离线玩家 Bob"));
        QCOMPARE(controller.launchState(), QString("idle"));
        QVERIFY2(controller.statusText().contains("选择或身份已变化"), qPrintable(controller.statusText()));
        release.release(1);
        QTRY_VERIFY_WITH_TIMEOUT(controller.canLaunch(), 5000);
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
    }

    // 实例切换/新建/删除、Java 指派与跟随、打开目录、删除后启动抑制与重新检查后重建。
    void instanceLifecycleAndJavaAssignment()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 1);
        const auto instancesFile = sample.temp.filePath("instances.json");
        InstancesController controller(optionsFor(sample, instancesFile));
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);

        // 未检查前不能新建实例。
        QVERIFY(!controller.createInstance("未就绪"));
        QVERIFY2(controller.actionError().contains("文件检查"), qPrintable(controller.actionError()));

        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.createInstance("生存实例"));
        InstanceStore reloaded(instancesFile, sample.temp.filePath("instances"));
        const auto survival = reloaded.instances().first();
        QCOMPARE(survival.name, QString("生存实例"));
        QCOMPARE(controller.currentInstanceId(), survival.id);
        QVERIFY(QFileInfo(survival.savesDirectory()).isDir());
        QVERIFY(QFileInfo(survival.modsDirectory()).isDir());
        QVERIFY(QFileInfo(survival.configDirectory()).isDir());
        QVERIFY(controller.statusText().contains("已创建实例"));
        QVERIFY(controller.canLaunch());
        QCOMPARE(controller.model()->rowCount(), 1);
        QCOMPARE(controller.model()->data(controller.model()->index(0), InstancesModel::ReadyTextRole).toString(), QString("就绪"));
        QVERIFY(controller.model()->data(controller.model()->index(0), InstancesModel::SelectedRole).toBool());
        QCOMPARE(controller.currentInstanceIndex(), 0);
        QVERIFY(controller.currentInstanceJavaText().contains("跟随检查结果"));

        // 新建第二个实例（留空名称：用版本号）；同一版本实例切换不重置检查结果。
        QVERIFY(controller.createInstance(""));
        reloaded.load();
        QCOMPARE(reloaded.instances().size(), 2);
        const auto creative = reloaded.selected();
        QVERIFY(creative.isValid());
        QVERIFY(creative.id != survival.id);
        QCOMPARE(creative.name, QString("1.20.1"));
        QVERIFY(controller.createInstance("第三个"));
        QVERIFY(!controller.selectInstance("不存在的实例"));
        QVERIFY(!controller.actionError().isEmpty());
        QVERIFY(controller.selectInstance(survival.id));
        QCOMPARE(controller.currentInstanceId(), survival.id);
        QVERIFY(controller.ready()); // 同版本实例切换不重新检查
        QVERIFY(controller.statusText().contains("已选择实例"));
        QVERIFY(controller.model()->data(controller.model()->index(0), InstancesModel::SelectedRole).toBool());

        // 指派 Java：写入实例的 javaChoice，只影响该实例；跟随检查结果清除指定。
        QVERIFY(controller.assignJava());
        reloaded.load();
        QCOMPARE(reloaded.instance(survival.id).javaChoice, sample.java + "/bin/java");
        QVERIFY(controller.currentInstanceHasJavaChoice());
        QVERIFY(controller.currentInstanceJavaText().contains("已指定"));
        QVERIFY(controller.currentInstanceJavaText().contains("Java 17.0.9"));
        QVERIFY(controller.canFollowJava());
        QVERIFY(controller.statusText().contains("只影响该实例"));
        QVERIFY(controller.followCheckedJava());
        reloaded.load();
        QVERIFY(reloaded.instance(survival.id).javaChoice.isEmpty());
        QVERIFY(!controller.currentInstanceHasJavaChoice());
        QVERIFY(controller.currentInstanceJavaText().contains("跟随检查结果"));
        QVERIFY(controller.statusText().contains("跟随检查结果"));

        // 打开实例目录：通过注入钩子，不真正启动文件管理器。
        QStringList opened;
        controller.setOpenFolderHandler([&opened](const QString &directory) {
            opened << directory;
            return true;
        });
        QVERIFY(controller.openInstanceFolder());
        QCOMPARE(opened.last(), survival.directory);
        QVERIFY(controller.openInstanceFolder(creative.id));
        QCOMPARE(opened.last(), creative.directory);

        // 删除当前选中的实例：只删它自己的目录；启动先被抑制，需重新检查或改选。
        QVERIFY(controller.selectInstance(creative.id));
        QVERIFY(controller.deleteInstance(creative.id));
        QVERIFY(controller.statusText().contains("已删除实例"));
        reloaded.load();
        QVERIFY(!reloaded.instance(creative.id).isValid());
        QVERIFY(!QFileInfo::exists(creative.directory));
        QVERIFY(QFileInfo::exists(survival.directory));
        QVERIFY(QFileInfo(survival.savesDirectory()).isDir());
        QVERIFY(controller.currentInstanceId().isEmpty());
        QVERIFY2(!controller.canLaunch(), "刚删除实例后不能靠启动静默重建");
        QVERIFY(!controller.launch());
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QCOMPARE(reloaded.instances().size(), 2); // 生存 + 第三个（未被删除）

        // 明确改选另一个实例：恢复可启动；启动使用该实例自己的目录。
        QVERIFY(controller.selectInstance(survival.id));
        QVERIFY(controller.canLaunch());
        QVERIFY(controller.launch());
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), survival.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);

        // 删除全部同版本实例后重新检查：启动时按检查结果重建默认实例。
        QVERIFY(controller.deleteInstance(survival.id));
        reloaded.load();
        for (const auto &item : reloaded.instances())
            QVERIFY(controller.deleteInstance(item.id));
        reloaded.load();
        QVERIFY(reloaded.instances().isEmpty());
        QVERIFY(!controller.canLaunch());
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.canLaunch());
        QVERIFY(controller.launch());
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        reloaded.load();
        QCOMPARE(reloaded.instances().size(), 1);
        QVERIFY(QFileInfo(reloaded.instances().first().savesDirectory()).isDir());
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
    }

    // 重启恢复上次实例并自动检查；失效实例不自动使用；迟到自动检查不覆盖新选择。
    void installedVersionUsesCurrentGameDirectoryAndSurvivesRestart()
    {
        Sample sample;
        sample.complete();
        const auto index = sample.temp.filePath("instances.json");
        auto options = optionsFor(sample, index);
        options.instancesRoot.clear();
        InstancesController controller(options);
        const auto java = sample.java + "/bin/java";
        controller.onVersionInstalled(sample.version, java);
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        const QString first = controller.currentInstanceId();
        QVERIFY(!first.isEmpty());
        QCOMPARE(controller.currentInstanceDirectory(), sample.game + "/instances/" + first);
        sample.put(controller.currentInstanceDirectory() + "/saves/original", "old save");
        controller.onVersionInstalled(sample.version, java);
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QCOMPARE(controller.instanceCount(), 1);
        const auto target = sample.temp.filePath("moved");
        InstanceStore store(index);
        QString error;
        QVERIFY2(store.relocate(target, &error), qPrintable(error));
        controller.reloadGameDirectory();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QCOMPARE(controller.gamePath(), target + "/versions/1.20.1");
        QCOMPARE(controller.currentInstanceDirectory(), target + "/instances/" + first);
        QVERIFY(QFileInfo::exists(controller.currentInstanceDirectory() + "/saves/original"));
        QVERIFY(controller.createInstance("第二个"));
        QCOMPARE(controller.instanceCount(), 2);
        const auto second = controller.currentInstanceId();
        QVERIFY(second != first);
        InstancesController restarted(options);
        QCOMPARE(restarted.currentInstanceDirectory(), target + "/instances/" + second);
        QCOMPARE(restarted.gamePath(), target + "/versions/1.20.1");
        QTRY_VERIFY_WITH_TIMEOUT(restarted.ready(), 5000);
        QVERIFY(restarted.selectInstance(first));
        QCOMPARE(restarted.currentInstanceDirectory(), target + "/instances/" + first);
    }

    void restoreSelectionAndInvalidRestore()
    {
        // 有效选择：构造控制器即恢复游戏目录、Java 与实例，并在首帧后自动检查。
        {
            Sample sample;
            sample.complete();
            const auto instancesFile = sample.temp.filePath("instances.json");
            InstanceStore store(instancesFile, sample.temp.filePath("instances"));
            const auto instance = store.create({sample.version, "上次实例", sample.java + "/bin/java"});
            QVERIFY(instance.isValid());
            InstancesController controller(optionsFor(sample, instancesFile));
            QCOMPARE(controller.gamePath(), sample.version);
            QCOMPARE(controller.currentInstanceId(), instance.id);
            QCOMPARE(controller.currentInstanceName(), QString("上次实例"));
            QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
            QCOMPARE(controller.badgeText(), QString("文件检查通过"));
            QVERIFY(controller.canLaunch());
            QCOMPARE(controller.currentInstanceJavaText().contains("跟随检查结果"), true);
        }

        // 上次实例指向的游戏版本目录已不存在：不自动使用，交给玩家重新选择。
        {
            Sample sample;
            sample.complete();
            const auto instancesFile = sample.temp.filePath("instances.json");
            InstanceStore store(instancesFile, sample.temp.filePath("instances"));
            const auto stale = store.create({sample.version, "失效实例", sample.java + "/bin/java"});
            QVERIFY(stale.isValid());
            QVERIFY(QDir(sample.version).removeRecursively());
            InstancesController controller(optionsFor(sample, instancesFile));
            QVERIFY(controller.gamePath().isEmpty());
            QCOMPARE(controller.badgeText(), QString("需要处理"));
            QVERIFY2(controller.statusText().contains("已不存在"), qPrintable(controller.statusText()));
            QCOMPARE(controller.currentInstanceId(), stale.id);
            QVERIFY(!controller.canLaunch());
            QTest::qWait(60);
            QVERIFY(!controller.checking());
            QVERIFY(controller.model()->rowCount() == 1);
        }

        // 恢复后的自动检查在途时玩家改选：迟到结果被丢弃，不覆盖新状态。
        {
            Sample sample;
            sample.complete();
            Sample other;
            other.complete();
            const auto instancesFile = sample.temp.filePath("instances.json");
            InstanceStore store(instancesFile, sample.temp.filePath("instances"));
            const auto instance = store.create({sample.version, "上次实例", sample.java + "/bin/java"});
            QVERIFY(instance.isValid());
            auto deferred = std::make_shared<DeferredCheck>();
            InstancesController controller(optionsFor(sample, instancesFile));
            controller.setReadinessCheck([deferred](const QString &, const QString &) { return deferred->future; });
            controller.refresh(); // 重新触发恢复检查（首帧后）
            QTRY_VERIFY_WITH_TIMEOUT(controller.checking(), 2000);
            controller.setGamePath(other.version);
            controller.setJavaPath(other.java);
            deferred->finish(readyReport(sample));
            QTRY_VERIFY_WITH_TIMEOUT(!controller.checking(), 5000);
            QVERIFY2(!controller.ready(), "迟到的自动检查结果不应覆盖玩家改选");
            QCOMPARE(controller.reportVersion(), QString());
            QCOMPARE(controller.gamePath(), other.version);
            QCOMPARE(controller.badgeText(), QString("等待检查"));
        }
    }

    // 直接按 id 启动：不依赖首页手动检查；一次至多一个；运行/停止/切换实例不串目录。
    void directLaunchWithoutManualCheckAndOneRunningAtATime()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("甲");
        const auto first = store.create(request);
        request.name = QStringLiteral("乙");
        const auto second = store.create(request);
        QVERIFY(first.isValid() && second.isValid());
        InstancesController controller(options);
        // 未经过手动检查：旧入口不可启动，但直接启动仍按设置执行检查并启动。
        QVERIFY(!controller.ready());
        QVERIFY(!controller.canLaunch());
        QVERIFY(controller.launchInstance(first.id));
        QCOMPARE(controller.runningInstanceId(), first.id);
        // 至多运行一个：准备/运行期间拒绝第二个实例，不改变运行目标。
        QVERIFY(!controller.launchInstance(second.id));
        QVERIFY2(controller.actionError().contains("一次只能运行一个"), qPrintable(controller.actionError()));
        QCOMPARE(controller.runningInstanceId(), first.id);
        QVERIFY(!controller.stopInstance(second.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), first.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QCOMPARE(controller.runningInstanceId(), first.id);
        // 停止指定实例后释放运行槽；其他 id 不能停止它。
        QVERIFY(controller.stopInstance(first.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
        QVERIFY(controller.runningInstanceId().isEmpty());
        QVERIFY(!controller.stopInstance(first.id));
        // 再启动同版本的另一个实例：使用它自己的实例目录。
        QVERIFY(QFile::remove(capture + "/args.txt"));
        QVERIFY(controller.launchInstance(second.id));
        QCOMPARE(controller.runningInstanceId(), second.id);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), second.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(second.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
        QVERIFY(controller.runningInstanceId().isEmpty());
    }

    // 启动时按有效检查开关执行：关闭完整性验证真实跳过校验但仍保留最低启动条件。
    void launchInstanceHonorsEffectiveCheckSwitches()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("校验");
        const auto instance = store.create(request);
        QVERIFY(instance.isValid());
        InstancesController controller(options);

        // 资源内容损坏（大小相同、SHA1 不符）：默认开启完整性验证时启动失败且不创建进程。
        sample.put(sample.game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "bad");
        QVERIFY(controller.launchInstance(instance.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("failed"), 8000);
        QVERIFY2(controller.launchFailureReason().contains("内容校验未通过"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QVERIFY(controller.runningInstanceId().isEmpty());

        // 关闭全局「验证游戏文件完整性」后立即生效：同一损坏内容不再阻止启动。
        GlobalCheckSettings checks;
        checks.verifyGame = false;
        QVERIFY(saveGlobalChecks(checks));
        controller.revalidateCheckSettings();
        QVERIFY(controller.launchInstance(instance.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), instance.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(instance.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);

        // 关闭验证仍保留最低启动条件：缺少库文件继续报告并阻止启动。
        QVERIFY(QFile::remove(capture + "/args.txt"));
        QVERIFY(QFile::remove(sample.game + "/libraries/core.jar"));
        QVERIFY(controller.launchInstance(instance.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("failed"), 8000);
        QVERIFY2(controller.launchFailureReason().contains("core.jar"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QVERIFY(controller.runningInstanceId().isEmpty());
    }

    // 同版多实例 + 实例 Java 指定：开启 Java 版本验证阻止版本不符；全局总开关与实例本地覆盖即时生效并记住本地值。
    void launchInstanceJavaOverrideAndGlobalMasterSwitch()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture17 = sample.temp.filePath("capture17");
        sample.scriptJava(capture17, 2);
        // 第二个假 Java：版本 8、本机架构，记录自己收到的参数。
        const auto capture8 = sample.temp.filePath("capture8");
        QVERIFY(QDir().mkpath(capture8));
        const auto jdk8 = sample.temp.filePath("jdk8");
        const auto java8 = jdk8 + "/bin/java";
        const QByteArray java8Script = "#!/bin/sh\n"
            "printf '%s\\n' \"$@\" > " + capture8.toUtf8() + "/args.txt\n"
            "printf 'Setting user: legacy\\n'\n"
            "printf 'Created: 1024x512x4 minecraft:textures/atlas/blocks.png-atlas\\n'\n"
            "sleep 2\n";
        sample.put(java8, java8Script);
        QVERIFY(QFile::setPermissions(java8, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                             | QFileDevice::ExeOwner));
        sample.put(jdk8 + "/release", "JAVA_VERSION=\"1.8.0_202\"\nOS_ARCH=\""
                                        + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("旧版 Java");
        const auto legacy = store.create(request);
        request.name = QStringLiteral("新版 Java");
        const auto modern = store.create(request);
        QVERIFY(legacy.isValid() && modern.isValid());
        QVERIFY(store.designateJava(legacy.id, java8));
        QVERIFY(store.select(modern.id));
        InstancesController controller(options);

        // 默认：游戏要求 Java 17，旧版 Java 8 被阻止，且不会使用任何 Java 启动。
        QVERIFY(!controller.launchInstance(legacy.id));
        QVERIFY2(controller.launchFailureReason().contains("游戏需要 Java 17"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(!QFileInfo::exists(capture8 + "/args.txt"));
        QVERIFY(!QFileInfo::exists(capture17 + "/args.txt"));
        QVERIFY(controller.runningInstanceId().isEmpty());

        // 全局关闭 Java 版本验证（总开关）：跟随全局的实例立即放行，使用实例指定的 Java 8。
        GlobalCheckSettings checks;
        checks.verifyJava = false;
        QVERIFY(saveGlobalChecks(checks));
        controller.revalidateCheckSettings();
        QVERIFY(controller.launchInstance(legacy.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture8 + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture8, "--gameDir"), legacy.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(legacy.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);

        // 全局重新开启；实例改为自定并记住 verifyJava=false：按本地值放行。
        QVERIFY(saveGlobalChecks(GlobalCheckSettings{}));
        QVERIFY(controller.updateInstance(legacy.id, QVariantMap{{QStringLiteral("useGlobalChecks"), false},
                                                               {QStringLiteral("verifyJava"), false}}));
        controller.revalidateCheckSettings();
        QVERIFY(QFile::remove(capture8 + "/args.txt"));
        QVERIFY(controller.launchInstance(legacy.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture8 + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture8, "--gameDir"), legacy.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(legacy.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);

        // 改回跟随全局（本地值仍被记住）：全局开启时重新按版本验证阻止；再切回自定仍按记住的 false 放行。
        QVERIFY(controller.updateInstance(legacy.id, QVariantMap{{QStringLiteral("useGlobalChecks"), true}}));
        QVERIFY(!controller.launchInstance(legacy.id));
        QVERIFY2(controller.launchFailureReason().contains("游戏需要 Java 17"),
                 qPrintable(controller.launchFailureReason()));
        const auto stored = controller.instanceDetails(legacy.id);
        QVERIFY(stored.value(QStringLiteral("useGlobalChecks")).toBool());
        QVERIFY(!stored.value(QStringLiteral("verifyJava")).toBool()); // 本地值保留
        QVERIFY(controller.updateInstance(legacy.id, QVariantMap{{QStringLiteral("useGlobalChecks"), false}}));
        QVERIFY(QFile::remove(capture8 + "/args.txt"));
        QVERIFY(controller.launchInstance(legacy.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture8 + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture8, "--gameDir"), legacy.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(legacy.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
    }

    // 直接启动固定目标：准备期间改选其他同版实例不影响目标；检查/设置变化使结果失效时不启动。
    void directLaunchPinsTargetAcrossSelectionAndSettingChanges()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("目标甲");
        const auto first = store.create(request);
        request.name = QStringLiteral("目标乙");
        const auto second = store.create(request);
        QVERIFY(first.isValid() && second.isValid());
        InstancesController controller(options);

        // 检查挂起时改选另一个同版本实例：直接启动仍以原 id 为目标，不取消也不串目录。
        auto pending = std::make_shared<DeferredCheck>();
        std::atomic_bool started{false};
        controller.setOptionsReadinessCheck([pending, &started](const QString &, const QString &,
                                                              const ReadinessOptions &) {
            started.store(true);
            return pending->future;
        });
        QVERIFY(controller.launchInstance(first.id));
        QTRY_VERIFY_WITH_TIMEOUT(started.load(), 5000);
        QVERIFY(controller.selectInstance(second.id));
        QCOMPARE(controller.runningInstanceId(), first.id);
        pending->finish(readyReport(sample));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), first.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QCOMPARE(controller.runningInstanceId(), first.id);
        QCOMPARE(controller.currentInstanceId(), second.id);
        QVERIFY(controller.stopInstance(first.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);

        // 检查挂起期间全局检查开关变化：结果失效，取消准备，迟到结果不会启动进程。
        QVERIFY(QFile::remove(capture + "/args.txt"));
        auto stale = std::make_shared<DeferredCheck>();
        started.store(false);
        controller.setOptionsReadinessCheck([stale, &started](const QString &, const QString &,
                                                           const ReadinessOptions &) {
            started.store(true);
            return stale->future;
        });
        QVERIFY(controller.launchInstance(first.id));
        QTRY_VERIFY_WITH_TIMEOUT(started.load(), 5000);
        GlobalCheckSettings off;
        off.verifyGame = false;
        QVERIFY(saveGlobalChecks(off));
        controller.revalidateCheckSettings();
        QVERIFY(controller.runningInstanceId().isEmpty());
        QCOMPARE(controller.launchState(), QString("idle"));
        stale->finish(readyReport(sample));
        QTest::qWait(150);
        QVERIFY2(!QFileInfo::exists(capture + "/args.txt"), "失效的检查结果不得启动进程");
        QVERIFY(controller.runningInstanceId().isEmpty());
        QCOMPARE(controller.launchState(), QString("idle"));
    }

    // 实例详情与局部更新：分组/图标/备注/名称/Java 指定/检查开关；模型角色与加载器标签不反向。
    void instanceDetailsUpdateAndModelRoles()
    {
        TempEnvHome home;
        Sample sample;
        sample.complete();
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("原实例");
        request.group = QStringLiteral("冒险");
        request.icon = QStringLiteral("grass");
        const auto created = store.create(request);
        QVERIFY(created.isValid());
        InstancesController controller(options);
        QSignalSpy changedSpy(&controller, &InstancesController::instancesChanged);

        const auto details = controller.instanceDetails(created.id);
        QCOMPARE(details.value("id").toString(), created.id);
        QCOMPARE(details.value("name").toString(), QString("原实例"));
        QCOMPARE(details.value("group").toString(), QString("冒险"));
        QCOMPARE(details.value("icon").toString(), QString("grass"));
        QCOMPARE(details.value("directory").toString(), created.directory);
        QCOMPARE(details.value("versionDirectory").toString(), QDir(sample.version).absolutePath());
        QCOMPARE(details.value("gameVersion").toString(), QString("1.20.1"));
        // 原版实例的加载器标签是「原版」，不是空白或把加载器版本判断写反。
        QCOMPARE(details.value("loaderText").toString(), QString("原版"));
        QCOMPARE(details.value("javaChoice").toString(), QString());
        QVERIFY(details.value("javaText").toString().contains("跟随检查结果"));
        QCOMPARE(details.value("notes").toString(), QString());
        QCOMPARE(details.value("useGlobalChecks").toBool(), true);
        QCOMPARE(details.value("verifyGame").toBool(), true);
        QCOMPARE(details.value("verifyJava").toBool(), true);
        QVERIFY(controller.instanceDetails(QStringLiteral("missing")).isEmpty());

        // 局部更新：只给 notes 时其他字段保持；解析出的布尔值兼容字符串。
        QVERIFY(controller.updateInstance(created.id, QVariantMap{{QStringLiteral("notes"), QStringLiteral("我的备注")}}));
        QCOMPARE(controller.instanceDetails(created.id).value("name").toString(), QString("原实例"));
        QCOMPARE(controller.instanceDetails(created.id).value("group").toString(), QString("冒险"));
        QCOMPARE(controller.instanceDetails(created.id).value("notes").toString(), QString("我的备注"));
        QVERIFY(changedSpy.count() >= 1);

        const auto java = sample.java + "/bin/java";
        const QVariantMap values{
            {QStringLiteral("name"), QStringLiteral("改名实例")},
            {QStringLiteral("group"), QStringLiteral("生存")},
            {QStringLiteral("icon"), QStringLiteral("pickaxe")},
            {QStringLiteral("notes"), QStringLiteral("第一行\n第二行")},
            {QStringLiteral("useGlobalChecks"), false},
            {QStringLiteral("verifyGame"), QStringLiteral("false")},
            {QStringLiteral("verifyJava"), 0},
            {QStringLiteral("javaChoice"), java},
        };
        QVERIFY(controller.updateInstance(created.id, values));
        const auto updated = controller.instanceDetails(created.id);
        QCOMPARE(updated.value("name").toString(), QString("改名实例"));
        QCOMPARE(updated.value("group").toString(), QString("生存"));
        QCOMPARE(updated.value("icon").toString(), QString("pickaxe"));
        QCOMPARE(updated.value("notes").toString(), QString("第一行\n第二行"));
        QCOMPARE(updated.value("useGlobalChecks").toBool(), false);
        QCOMPARE(updated.value("verifyGame").toBool(), false);
        QCOMPARE(updated.value("verifyJava").toBool(), false);
        QCOMPARE(updated.value("javaChoice").toString(), QFileInfo(java).absoluteFilePath());
        QVERIFY(updated.value("javaText").toString().contains("已指定"));
        QCOMPARE(controller.currentInstanceName(), QString("改名实例"));
        QVERIFY(controller.currentInstanceJavaText().contains("已指定"));
        // 模型角色：groupName 与 instanceIcon 供实例列表/管理窗口分组和图标。
        const auto index = controller.model()->index(0);
        QCOMPARE(controller.model()->data(index, InstancesModel::GroupNameRole).toString(), QString("生存"));
        QCOMPARE(controller.model()->data(index, InstancesModel::InstanceIconRole).toString(), QString("pickaxe"));
        QCOMPARE(controller.model()->data(index, InstancesModel::NameRole).toString(), QString("改名实例"));
        QCOMPARE(controller.model()->roleNames().value(InstancesModel::GroupNameRole), QByteArray("groupName"));
        QCOMPARE(controller.model()->roleNames().value(InstancesModel::InstanceIconRole), QByteArray("instanceIcon"));
        // 局部覆盖持久化：重新读取实例索引后仍在。
        InstanceStore reloaded(options.instancesFile, options.instancesRoot);
        const auto persisted = reloaded.instance(created.id);
        QCOMPARE(persisted.useGlobalChecks, false);
        QCOMPARE(persisted.verifyGame, false);
        QCOMPARE(persisted.verifyJava, false);
        QCOMPARE(persisted.notes, QString("第一行\n第二行"));
        QCOMPARE(persisted.javaChoice, QFileInfo(java).absoluteFilePath());

        // 空串取消 Java 指定；非法名称/备注被拒绝且保留原值。
        QVERIFY(controller.updateInstance(created.id, QVariantMap{{QStringLiteral("javaChoice"), QString()}}));
        QCOMPARE(controller.instanceDetails(created.id).value("javaChoice").toString(), QString());
        QVERIFY(controller.currentInstanceJavaText().contains("跟随检查结果"));
        QVERIFY(!controller.updateInstance(created.id, QVariantMap{{QStringLiteral("name"), QStringLiteral("  ")}}));
        QVERIFY2(controller.actionError().contains("实例名"), qPrintable(controller.actionError()));
        QVERIFY(!controller.updateInstance(created.id, QVariantMap{{QStringLiteral("notes"), QString(10001, 'x')}}));
        QVERIFY(!controller.updateInstance(created.id, QVariantMap{{QStringLiteral("icon"), QStringLiteral("a/b")}}));
        QVERIFY(!controller.updateInstance(created.id, QVariantMap{{QStringLiteral("javaChoice"), sample.temp.filePath("nope/java")}}));
        QVERIFY(!controller.updateInstance(QStringLiteral("missing"), QVariantMap{{QStringLiteral("name"), QStringLiteral("x")}}));
        const auto unchanged = controller.instanceDetails(created.id);
        QCOMPARE(unchanged.value("name").toString(), QString("改名实例"));
        QCOMPARE(unchanged.value("notes").toString(), QString("第一行\n第二行"));
        QCOMPARE(unchanged.value("icon").toString(), QString("pickaxe"));
    }

    // 版本清单提示：后台读取并更新最新正式版/最新快照；失败保留错误说明。
    void versionRefreshHints()
    {
        Sample sample;
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        CatalogSetup setup;
        setup.cache.directory = sample.cache;
        QByteArray requested;
        setup.fetch = [&requested](const QUrl &url, QByteArray *body, QString *error) {
            requested = url.toString().toUtf8();
            *body = manifestJson;

            Q_UNUSED(error);
            return true;
        };
        controller.setCatalogSetup(setup);
        controller.refreshVersions();
        QTRY_COMPARE_WITH_TIMEOUT(controller.latestRelease(), QString("1.21.4"), 5000);
        QCOMPARE(controller.latestSnapshot(), QString("25w01a"));
        QVERIFY(!controller.versionsRefreshing());
        QVERIFY(controller.versionsError().isEmpty());
        QVERIFY(requested.contains("version_manifest_v2.json"));

        // 取数失败：给出错误说明，不崩溃且不覆盖已有提示。
        CatalogSetup failing;
        failing.cache.directory = sample.temp.filePath("empty-cache");
        failing.fetch = [](const QUrl &, QByteArray *, QString *error) {
            if (error) *error = "网络不可用";
            return false;
        };
        controller.setCatalogSetup(failing);
        controller.refreshVersions();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.versionsError().isEmpty(), 5000);
        QVERIFY(!controller.versionsRefreshing());
        QCOMPARE(controller.latestRelease(), QString("1.21.4"));
    }

    // 构造选项：不读取引导设置时 Java 为空=自动；显式路径与默认离线身份可用。
    void optionsAndDefaultIdentity()
    {
        Sample sample;
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.javaPath.clear();
        InstancesController controller(options);
        QVERIFY(controller.javaPath().isEmpty());
        QCOMPARE(controller.identitySummary(), QString("离线玩家 Player"));
        QVERIFY(controller.identityName() == "Player");
        QVERIFY(!controller.identityOnline());
        // 离线玩家名为空时给出身份摘要。
        controller.setIdentityProvider([] {
            LaunchIdentity identity;
            identity.online = false;
            return identity;
        });
        QCOMPARE(controller.identitySummary(), QString("未选择账号"));
        // 未就绪时直接启动：说明需先检查。
        QVERIFY(!controller.launch());
        QVERIFY(controller.actionError().contains("文件检查"));
    }

    // 版本组件变更后原位刷新：保持当前已选实例；当前实例的 Java 变化使旧检查报告失效，
    // 其他实例的组件变更不影响当前选择与当前报告。
    void componentsChangedKeepsSelectionAndRefreshesState()
    {
        Sample sample;
        sample.complete();
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("甲");
        const auto first = store.create(request);
        request.name = QStringLiteral("乙");
        const auto second = store.create(request);
        QVERIFY(first.isValid() && second.isValid());
        const auto secondPlan = components::current(second);
        QCOMPARE(secondPlan.versionDirectory, sample.version);
        QCOMPARE(secondPlan.javaExecutable, sample.java + "/bin/java");
        QCOMPARE(secondPlan.minecraft, QString("1.20.1"));

        // 另一份可用的 Java 运行时：组件方案改了 Java 字段后应同步到实例与首页上下文。
        const auto jdk2 = sample.temp.filePath("jdk2");
        sample.put(jdk2 + "/bin/java", "inert");
        QFile::setPermissions(jdk2 + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        sample.put(jdk2 + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
                   + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");

        InstancesController controller(options);
        QCOMPARE(controller.currentInstanceId(), second.id);
        QCOMPARE(controller.instanceCount(), 2);
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.canLaunch());

        // 当前实例的组件变更（Java 字段变化）：保持选择不变；旧报告失效并清除。
        auto changed = secondPlan;
        changed.javaExecutable = jdk2 + "/bin/java";
        QString error;
        QVERIFY2(store.applyComponents(second.id, changed, &error), qPrintable(error));
        controller.componentsChanged(second.id);
        QCOMPARE(controller.currentInstanceId(), second.id);
        QCOMPARE(controller.currentInstanceName(), QStringLiteral("乙"));
        QCOMPARE(controller.instanceCount(), 2);
        QCOMPARE(controller.javaPath(), jdk2 + "/bin/java");
        QVERIFY2(!controller.ready(), "组件换了当前实例的 Java 后旧检查报告应失效");
        QCOMPARE(controller.badgeText(), QString("等待检查"));
        QVERIFY2(controller.statusText().contains("组件"), qPrintable(controller.statusText()));
        QVERIFY(!controller.canLaunch());
        // 重新检查通过后恢复可启动（新 Java 起作用）。
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.canLaunch());
        QVERIFY2(controller.reportJavaText().contains("17.0.9"), qPrintable(controller.reportJavaText()));

        // 非当前实例的组件变更：保持当前选择与当前报告，不改写当前实例的状态。
        auto otherPlan = components::current(first);
        otherPlan.patches = {components::Patch{QString(64, QLatin1Char('a')),
                                                QStringLiteral("first.jar"), true}};
        QVERIFY2(store.applyComponents(first.id, otherPlan, &error), qPrintable(error));
        controller.componentsChanged(first.id);
        QCOMPARE(controller.currentInstanceId(), second.id);
        QCOMPARE(controller.currentInstanceName(), QStringLiteral("乙"));
        QVERIFY(controller.ready());
        QVERIFY2(controller.statusText().contains("组件"), qPrintable(controller.statusText()));
        // 另一个实例的组件记录确实持久化，当前实例的记录没有被串改。
        store.load();
        QCOMPARE(store.instance(first.id).components.patches.size(), 1);
        QCOMPARE(store.instance(second.id).components.patches.size(), 0);

        // 未知 id：只刷新，不改变选择，不崩溃。
        controller.componentsChanged(QStringLiteral("missing"));
        QCOMPARE(controller.currentInstanceId(), second.id);
        QVERIFY(controller.ready());
    }

    // 组件/安装/目录切换任务占用实例时，旧 launch() 与直接 launchInstance 都不能启动，
    // 实例也不能删除；任务结束后恢复正常；其他实例不受影响。
    void componentBusyCheckBlocksLaunchAndDelete()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("忙碌");
        const auto instance = store.create(request);
        request.name = QStringLiteral("其他");
        const auto other = store.create(request);
        QVERIFY(instance.isValid() && other.isValid());
        InstancesController controller(options);
        QString busyId;
        controller.setComponentBusyCheck([&busyId](const QString &id) {
            return busyId.size() > 0 && id == busyId;
        });

        // 旧 launch() 依赖当前选择：当前实例（其他）忙碌时拒绝，并说明原因。
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QCOMPARE(controller.currentInstanceId(), other.id);
        busyId = other.id;
        QVERIFY(!controller.canLaunch());
        QVERIFY(!controller.launch());
        QVERIFY2(controller.launchFailureReason().contains("组件"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY2(controller.launchFailureReason().contains("暂不能启动"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QVERIFY(!controller.running());
        QVERIFY(controller.runningInstanceId().isEmpty());
        QVERIFY(!controller.deleteInstance(other.id));
        QVERIFY2(controller.actionError().contains("组件"), qPrintable(controller.actionError()));
        QCOMPARE(controller.instanceCount(), 2);

        // 非忙碌实例的直接启动不受影响；占用中的实例不能启动或删除。
        busyId = instance.id;
        QVERIFY(controller.launchInstance(other.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), other.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(other.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
        QVERIFY(QFile::remove(capture + "/args.txt"));

        QVERIFY(!controller.launchInstance(instance.id));
        QVERIFY2(controller.launchFailureReason().contains("组件"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY2(controller.launchFailureReason().contains("暂不能启动"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QVERIFY(controller.runningInstanceId().isEmpty());
        QVERIFY(!controller.deleteInstance(instance.id));
        QVERIFY2(controller.actionError().contains("组件"), qPrintable(controller.actionError()));
        QCOMPARE(controller.instanceCount(), 2);

        // 任务结束：可启动，可删除（只影响该实例，另一个实例与选择保持）。
        busyId.clear();
        QVERIFY(controller.launchInstance(instance.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args.txt"), 8000);
        QCOMPARE(capturedArgument(capture, "--gameDir"), instance.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(instance.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
        QVERIFY(controller.deleteInstance(instance.id));
        QCOMPARE(controller.instanceCount(), 1);
        QCOMPARE(controller.currentInstanceId(), other.id);
    }

    // 直接启动准备期间组件变化：旧方案准备的进程不得启动；再次启动使用新方案与新 Java。
    void componentChangeDuringDirectPreparationCancelsOldPlan()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("准备中");
        const auto instance = store.create(request);
        QVERIFY(instance.isValid());

        // 另一份可用的脚本 Java：组件把实例切到它之后，新启动应使用它。
        const auto jdk2 = sample.temp.filePath("jdk2");
        sample.put(jdk2 + "/release", "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
                   + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        sample.put(jdk2 + "/bin/java", "#!/bin/sh\nprintf '%s\\n' \"$@\" > \""
                   + capture.toUtf8() + "/args2.txt\"\nprintf 'Created: 1024x512x4 "
                   "minecraft:textures/atlas/blocks.png-atlas\\n'\nsleep 2\n");
        QFile::setPermissions(jdk2 + "/bin/java", QFileDevice::ReadOwner | QFileDevice::ExeOwner);

        InstancesController controller(options);
        QSemaphore entered;
        QSemaphore release;
        LaunchRequest captured;
        bool gate = true;
        controller.setLaunchPreparation([&](const LaunchRequest &launchRequest,
                                           const LaunchCancelToken &cancel) {
            if (gate) {
                captured = launchRequest;
                entered.release();
                release.acquire();
            }
            return prepareLaunch(launchRequest, RuntimeEnvironment::detected(), cancel);
        });
        QVERIFY(controller.launchInstance(instance.id));
        QVERIFY2(entered.tryAcquire(1, 3000), "启动准备没有开始");
        QCOMPARE(captured.components.versionDirectory, sample.version);
        QCOMPARE(captured.components.javaExecutable, sample.java + "/bin/java");
        QVERIFY(captured.components.patches.size() == 0);

        // 准备期间组件变更（Java 字段）：旧准备完成时复核失败并被取消，不创建进程。
        auto changed = components::current(store.instance(instance.id));
        changed.javaExecutable = jdk2 + "/bin/java";
        QString error;
        QVERIFY2(store.applyComponents(instance.id, changed, &error), qPrintable(error));
        controller.componentsChanged(instance.id);
        QCOMPARE(controller.currentInstanceId(), instance.id);
        release.release(1);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("failed"), 8000);
        QVERIFY2(controller.launchFailureReason().contains("实例组件在启动准备期间发生变化"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(controller.runningInstanceId().isEmpty());
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
        QVERIFY(!QFileInfo::exists(capture + "/args2.txt"));

        // 重新启动：请求携带新方案与新 Java，真实启动使用它。
        gate = false;
        controller.setLaunchPreparation([&captured](const LaunchRequest &launchRequest,
                                                    const LaunchCancelToken &cancel) {
            captured = launchRequest;
            return prepareLaunch(launchRequest, RuntimeEnvironment::detected(), cancel);
        });
        QVERIFY(controller.launchInstance(instance.id));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capture + "/args2.txt"), 8000);
        QCOMPARE(captured.javaExecutable, jdk2 + "/bin/java");
        QCOMPARE(captured.components.javaExecutable, jdk2 + "/bin/java");
        QCOMPARE(captured.components.versionDirectory, sample.version);
        QFile secondArgs(capture + "/args2.txt");
        QVERIFY(secondArgs.open(QIODevice::ReadOnly));
        const auto secondLines = QString::fromUtf8(secondArgs.readAll()).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(secondLines.value(secondLines.indexOf("--gameDir") + 1), instance.directory);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("running"), 8000);
        QVERIFY(controller.stopInstance(instance.id));
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("idle"), 8000);
    }

    // 旧 launch() 准备期间组件变化：同样不能沿用旧方案启动进程。
    void componentChangeDuringLegacyPreparationCancelsOldPlan()
    {
#ifndef Q_OS_LINUX
        QSKIP("The fake Java executable is a POSIX shell script.");
#endif
        TempEnvHome home;
        Sample sample;
        sample.complete();
        const auto capture = sample.temp.filePath("capture");
        sample.scriptJava(capture, 2);
        auto options = optionsFor(sample, sample.temp.filePath("instances.json"));
        options.autoCheckOnRestore = false;
        InstanceStore store(options.instancesFile, options.instancesRoot);
        InstanceRequest request;
        request.versionDirectory = sample.version;
        request.javaExecutable = sample.java + "/bin/java";
        request.name = QStringLiteral("旧入口");
        const auto instance = store.create(request);
        QVERIFY(instance.isValid());
        InstancesController controller(options);
        QSemaphore entered;
        QSemaphore release;
        LaunchRequest captured;
        controller.setLaunchPreparation([&](const LaunchRequest &launchRequest,
                                           const LaunchCancelToken &cancel) {
            captured = launchRequest;
            entered.release();
            release.acquire();
            return prepareLaunch(launchRequest, RuntimeEnvironment::detected(), cancel);
        });
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.launch());
        QVERIFY2(entered.tryAcquire(1, 3000), "启动准备没有开始");
        QCOMPARE(captured.components.versionDirectory, sample.version);
        QCOMPARE(captured.components.javaExecutable, sample.java + "/bin/java");

        // 准备期间组件变更（新增核心补丁）：旧方案准备的进程不得启动。
        auto changed = components::current(store.instance(instance.id));
        changed.patches = {components::Patch{QString(64, QLatin1Char('a')),
                                             QStringLiteral("late.jar"), true}};
        QString error;
        QVERIFY2(store.applyComponents(instance.id, changed, &error), qPrintable(error));
        controller.componentsChanged(instance.id);
        QCOMPARE(controller.currentInstanceId(), instance.id);
        release.release(1);
        QTRY_COMPARE_WITH_TIMEOUT(controller.launchState(), QString("failed"), 8000);
        QVERIFY2(controller.launchFailureReason().contains("实例组件在启动准备期间发生变化"),
                 qPrintable(controller.launchFailureReason()));
        QVERIFY(controller.runningInstanceId().isEmpty());
        QVERIFY(!QFileInfo::exists(capture + "/args.txt"));
    }

    // 语言热切换：默认 badge/status 与窗口偏好提示都是启动器自有文案，读取时按当前语言渲染；
    // 切换只发只读通知，不重新读取/发布实例索引，也不改变检查与启动状态。
    void defaultStateTextsRetranslateOnLanguageChange()
    {
        TempEnvHome home;
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        const QString zhBadge = controller.badgeText();
        const QString zhStatus = controller.statusText();
        const QString zhWindowText = controller.windowPreferenceText();
        const QString zhWindowHint = controller.windowPreferenceHint();
        QCOMPARE(zhBadge, i18n::text("instance.badge.waiting"));
        QCOMPARE(zhStatus, i18n::text("instance.status.check_no_change"));
        QVERIFY(!zhWindowText.isEmpty());
        QSignalSpy statusSpy(&controller, &InstancesController::statusChanged);
        QSignalSpy instancesSpy(&controller, &InstancesController::instancesChanged);
        QSignalSpy windowSpy(&controller, &InstancesController::windowPreferenceChanged);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QVERIFY2(statusSpy.count() >= 1, "语言切换应通知 badge/status 刷新");
        QVERIFY2(windowSpy.count() >= 1, "语言切换应通知窗口偏好提示刷新");
        QCOMPARE(controller.badgeText(), i18n::text("instance.badge.waiting"));
        QCOMPARE(controller.statusText(), i18n::text("instance.status.check_no_change"));
        QVERIFY2(controller.badgeText() != zhBadge, qPrintable(controller.badgeText()));
        QVERIFY2(controller.statusText() != zhStatus, qPrintable(controller.statusText()));
        QVERIFY2(controller.windowPreferenceText() != zhWindowText,
                 qPrintable(controller.windowPreferenceText()));
        QVERIFY2(controller.windowPreferenceHint() != zhWindowHint,
                 qPrintable(controller.windowPreferenceHint()));
        // 只读通知：不重新读取或发布实例索引，也不改变检查状态。
        QCOMPARE(instancesSpy.count(), 0);
        QVERIFY(!controller.checking());
        QVERIFY(!controller.running());

        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(controller.badgeText(), zhBadge);
        QCOMPARE(controller.statusText(), zhStatus);
        QCOMPARE(controller.windowPreferenceText(), zhWindowText);
    }

    // 操作错误与状态栏是启动器自有文案：语言切换后重译，操作结果与实例索引保持原样。
    void actionErrorRetranslatesOnLanguageChange()
    {
        TempEnvHome home;
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        QVERIFY(!controller.selectInstance(QStringLiteral("missing-instance")));
        const QString zhError = controller.actionError();
        QCOMPARE(zhError, i18n::text("instance.error.select_valid_instance"));
        QCOMPARE(controller.statusText(), zhError);
        QSignalSpy actionSpy(&controller, &InstancesController::actionErrorChanged);
        QSignalSpy statusSpy(&controller, &InstancesController::statusChanged);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QVERIFY2(actionSpy.count() >= 1, "语言切换应通知操作错误刷新");
        QVERIFY2(statusSpy.count() >= 1, "语言切换应通知状态栏刷新");
        QVERIFY2(controller.actionError() != zhError, qPrintable(controller.actionError()));
        QCOMPARE(controller.actionError(), i18n::text("instance.error.select_valid_instance"));
        QCOMPARE(controller.statusText(), controller.actionError());
        // 操作没有重放：实例索引与选择仍是原来的空态。
        QCOMPARE(controller.instanceCount(), 0);
        QVERIFY(controller.currentInstanceId().isEmpty());

        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(controller.actionError(), zhError);
    }

    // 可从本控制器生成的启动阶段/原因/建议/检查报告在语言切换后重译；
    // 启动状态、启动次数、检查进行中的状态与游戏目录都保持不变。
    void launchPhaseTextsRetranslateOnLanguageChange()
    {
        TempEnvHome home;
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        DeferredCheck deferred;
        controller.setOptionsReadinessCheck([&deferred](const QString &, const QString &,
                                                        const ReadinessOptions &) {
            return deferred.future;
        });
        controller.setGamePath(sample.version);
        controller.setJavaPath(sample.java);
        controller.startCheck();
        QVERIFY(controller.checking());
        QVERIFY(!controller.launch());
        QCOMPARE(controller.launchState(), QString("failed"));
        QCOMPARE(controller.launchPhaseText(), i18n::text("instance.launch.title.cannot_start"));
        QCOMPARE(controller.launchDetail(), i18n::text("instance.launch.reason.checking"));
        QCOMPARE(controller.launchFailureReason(), i18n::text("instance.launch.reason.checking"));
        QCOMPARE(controller.launchSuggestion(), i18n::text("instance.launch.suggestion.wait_check"));
        QCOMPARE(controller.badgeText(), i18n::text("instance.badge.needs_action"));
        const QString zhPhase = controller.launchPhaseText();
        const QString zhReason = controller.launchFailureReason();
        const QString zhSuggestion = controller.launchSuggestion();
        const QStringList zhIssues = controller.issues();
        QCOMPARE(zhIssues.size(), 2);
        const QString zhDiagnostics = controller.diagnosticsText();
        const int launchCount = controller.launchCount();
        const QString gamePath = controller.gamePath();
        QSignalSpy launchSpy(&controller, &InstancesController::launchChanged);
        QSignalSpy reportSpy(&controller, &InstancesController::reportChanged);
        QSignalSpy diagnosticsSpy(&controller, &InstancesController::diagnosticsChanged);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QVERIFY2(launchSpy.count() >= 1, "语言切换应通知启动阶段刷新");
        QVERIFY2(reportSpy.count() >= 1, "语言切换应通知检查报告刷新");
        QVERIFY2(diagnosticsSpy.count() >= 1, "语言切换应通知诊断文本刷新");
        QCOMPARE(controller.launchPhaseText(), i18n::text("instance.launch.title.cannot_start"));
        QCOMPARE(controller.launchDetail(), i18n::text("instance.launch.reason.checking"));
        QCOMPARE(controller.launchFailureReason(), i18n::text("instance.launch.reason.checking"));
        QCOMPARE(controller.launchSuggestion(), i18n::text("instance.launch.suggestion.wait_check"));
        QCOMPARE(controller.badgeText(), i18n::text("instance.badge.needs_action"));
        QCOMPARE(controller.statusText(), i18n::text("instance.launch.reason.checking"));
        QVERIFY2(controller.launchPhaseText() != zhPhase, qPrintable(controller.launchPhaseText()));
        QVERIFY2(controller.launchFailureReason() != zhReason,
                 qPrintable(controller.launchFailureReason()));
        QVERIFY2(controller.launchSuggestion() != zhSuggestion,
                 qPrintable(controller.launchSuggestion()));
        const QStringList enIssues = controller.issues();
        QCOMPARE(enIssues.size(), 2);
        QVERIFY2(enIssues.at(0) != zhIssues.at(0), qPrintable(enIssues.at(0)));
        QVERIFY2(enIssues.at(0).startsWith(i18n::text("instance.report.reason_prefix")),
                 qPrintable(enIssues.at(0)));
        QVERIFY2(enIssues.at(0).endsWith(i18n::text("instance.launch.reason.checking")),
                 qPrintable(enIssues.at(0)));
        QVERIFY2(controller.diagnosticsText() != zhDiagnostics, "诊断文本应随语言重译");
        // 启动/检查状态保持不变：语言切换不取消检查、不重新发起启动、不改变目标。
        QCOMPARE(controller.launchState(), QString("failed"));
        QCOMPARE(controller.launchCount(), launchCount);
        QVERIFY(controller.checking());
        QCOMPARE(controller.gamePath(), gamePath);
        QVERIFY(!controller.running());

        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(controller.launchDetail(), zhReason);
        QCOMPARE(controller.issues(), zhIssues);
        deferred.finish(readyReport(sample));
        QTRY_VERIFY_WITH_TIMEOUT(!controller.checking(), 5000);
    }

    // 列表行与实例详情中由启动器生成的说明（加载器、Java、就绪状态）随语言切换重译；
    // 实例索引与当前选择不变，不重扫磁盘也不改变就绪状态。
    void listAndDetailTextsRetranslateOnLanguageChange()
    {
        TempEnvHome home;
        RestoreChineseLanguage restore;
        QString error;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        Sample sample;
        sample.complete();
        InstancesController controller(optionsFor(sample, sample.temp.filePath("instances.json")));
        controller.setJavaPath(sample.java);
        controller.setGamePath(sample.version);
        controller.startCheck();
        QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
        QVERIFY(controller.createInstance(QString()));
        QCOMPARE(controller.instanceCount(), 1);
        InstancesModel *model = controller.model();
        QCOMPARE(model->rowCount(), 1);
        const QString id = controller.currentInstanceId();
        QVERIFY(!id.isEmpty());
        const QModelIndex row = model->index(0, 0);
        const QString zhLoader = model->data(row, InstancesModel::LoaderTextRole).toString();
        const QString zhJava = model->data(row, InstancesModel::JavaTextRole).toString();
        const QString zhTip = model->data(row, InstancesModel::JavaTipRole).toString();
        const QString zhReady = model->data(row, InstancesModel::ReadyTextRole).toString();
        QCOMPARE(zhLoader, i18n::text("instance.loader.vanilla"));
        QCOMPARE(zhReady, i18n::text("instance.state.ready"));
        QVERIFY(!zhJava.isEmpty());
        QVERIFY(!zhTip.isEmpty());
        QCOMPARE(controller.currentInstanceLoaderText(), zhLoader);
        QCOMPARE(controller.instanceDetails(id).value(QStringLiteral("loaderText")).toString(), zhLoader);
        QCOMPARE(controller.instanceDetails(id).value(QStringLiteral("javaText")).toString(), zhJava);
        QSignalSpy modelSpy(model, &QAbstractItemModel::dataChanged);

        QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
        QVERIFY2(modelSpy.count() >= 1, "语言切换应通知列表行文本刷新");
        const QString enLoader = model->data(row, InstancesModel::LoaderTextRole).toString();
        const QString enReady = model->data(row, InstancesModel::ReadyTextRole).toString();
        QCOMPARE(enLoader, i18n::text("instance.loader.vanilla"));
        QCOMPARE(enReady, i18n::text("instance.state.ready"));
        QVERIFY2(enLoader != zhLoader, qPrintable(enLoader));
        QVERIFY2(enReady != zhReady, qPrintable(enReady));
        QVERIFY2(model->data(row, InstancesModel::JavaTextRole).toString() != zhJava,
                 qPrintable(model->data(row, InstancesModel::JavaTextRole).toString()));
        QVERIFY2(model->data(row, InstancesModel::JavaTipRole).toString() != zhTip,
                 qPrintable(model->data(row, InstancesModel::JavaTipRole).toString()));
        QCOMPARE(controller.currentInstanceLoaderText(), enLoader);
        QCOMPARE(controller.instanceDetails(id).value(QStringLiteral("loaderText")).toString(), enLoader);
        QCOMPARE(controller.instanceDetails(id).value(QStringLiteral("javaText")).toString(),
                 model->data(row, InstancesModel::JavaTextRole).toString());
        // 实例索引、选择与就绪状态都不因语言切换改变。
        QCOMPARE(controller.instanceCount(), 1);
        QCOMPARE(controller.currentInstanceId(), id);
        QCOMPARE(controller.gamePath(), sample.version);
        QVERIFY(controller.ready());

        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
        QCOMPARE(model->data(row, InstancesModel::LoaderTextRole).toString(), zhLoader);
        QCOMPARE(model->data(row, InstancesModel::ReadyTextRole).toString(), zhReady);
    }
};

QTEST_MAIN(InstancesControllerTests)
#include "tst_instancescontroller.moc"
