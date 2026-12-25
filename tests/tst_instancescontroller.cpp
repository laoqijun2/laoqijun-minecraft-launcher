#include "instancescontroller.h"
#include "catalog.h"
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
};

QTEST_MAIN(InstancesControllerTests)
#include "tst_instancescontroller.moc"
