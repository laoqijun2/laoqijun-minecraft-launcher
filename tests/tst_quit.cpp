#include "appcontroller.h"

#include "auth.h"
#include "windowpolicy.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <QtTest>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace {
// 自旋等待后台线程达到某个状态；期间处理事件循环，行为与真实退出等待一致。
bool waitForFlag(const std::atomic_bool &flag, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!flag.load() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
    return flag.load();
}

// 模拟真实环回回调的等待实现：阻塞到 cancel() 被调用（最多 10 秒，避免测试挂死）。
struct BlockingCallback : AuthCallback {
    QUrl redirectUri() const override { return QUrl("http://localhost:65535/"); }

    AuthCallbackResult wait() override
    {
        started.store(true);
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_for(lock, std::chrono::seconds(10), [this] { return cancelled.load(); });
        AuthCallbackResult result;
        result.cancelled = cancelled.load();
        if (!result.cancelled) result.error = "等待超时";
        return result;
    }

    void cancel() override
    {
        cancelled.store(true);
        cv.notify_all();
    }

    std::atomic_bool started{false};
    std::atomic_bool cancelled{false};
    std::mutex mutex;
    std::condition_variable cv;
};

AuthResponse jsonResponse(int status, const QJsonObject &object)
{
    AuthResponse response;
    response.status = status;
    response.body = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return response;
}
} // namespace

class QuitTests : public QObject {
    Q_OBJECT

private slots:
    // requestClose 只弹确认、不退出；取消后任务继续。
    void requestCloseShowsDialogAndCancelKeepsTasksRunning()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        QSignalSpy dialogSpy(&controller, &AppController::quitDialogVisibleChanged);
        QSignalSpy quitSpy(&controller, &AppController::quitRequested);
        int cancelled = 0;
        const QString taskId = controller.registerCancelable(
            "auth", QString(), [&] { ++cancelled; });
        QVERIFY(!taskId.isEmpty());

        controller.requestClose();
        QCOMPARE(controller.quitDialogVisible(), true);
        QCOMPARE(controller.property("quitDialogVisible").toBool(), true);
        QCOMPARE(controller.quitting(), false);
        QCOMPARE(controller.canQuit(), true);
        QCOMPARE(quitSpy.count(), 0);
        QCOMPARE(dialogSpy.count(), 1);
        // 确认框已显示时重复 requestClose 不再重复发信号。
        controller.requestClose();
        QCOMPARE(dialogSpy.count(), 1);

        controller.cancelClose();
        QCOMPARE(controller.quitDialogVisible(), false);
        QCOMPARE(controller.quitting(), false);
        QCOMPARE(quitSpy.count(), 0);
        QCOMPARE(cancelled, 0);
        QCOMPARE(controller.activeTaskCount(), 1);
        QCOMPARE(controller.hasActiveTasks(), true);
    }

    void busySummaryAndDescriptionFollowRegisteredTasks()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        QSignalSpy busySpy(&controller, &AppController::busyChanged);
        QCOMPARE(controller.busySummary(), QString());
        QCOMPARE(controller.hasActiveTasks(), false);
        QVERIFY(controller.quitDescription().contains("确定要退出启动器吗？"));
        QVERIFY(!controller.quitDescription().contains("以下任务正在进行"));
        QVERIFY(!controller.quitDescription().contains("游戏正在运行"));

        const QString download = controller.registerCancelable("download", "1.20.1", [] {});
        const QString auth = controller.registerCancelable("auth", QString(), [] {});
        const QString launch = controller.registerCancelable("launch", QString(), [] {});
        const QString catalog = controller.registerCancelable("catalog", QString(), [] {});
        const QString mods = controller.registerCancelable("mods", QString(), [] {});
        const QString readiness = controller.registerCancelable("readiness", QString(), [] {});
        QCOMPARE(controller.busySummary(),
                 QString("下载或安装（1.20.1）、微软登录、启动准备、版本清单、模组前置库、就绪检查"));
        QCOMPARE(controller.property("busySummary").toString(), controller.busySummary());
        QCOMPARE(controller.activeTaskCount(), 6);
        QVERIFY(busySpy.count() >= 6);
        const QString description = controller.quitDescription();
        QVERIFY(description.contains("以下任务正在进行"));
        QVERIFY(description.contains("下载或安装（1.20.1）"));
        QVERIFY(description.contains("微软登录"));
        QVERIFY(description.contains("已下载的部分会保留"));

        // 任务完成后自行注销：摘要同步缩短。
        controller.removeCancelable(download);
        QVERIFY(!controller.busySummary().contains("下载或安装"));
        QCOMPARE(controller.activeTaskCount(), 5);
        controller.removeCancelable(launch);
        controller.removeCancelable(catalog);
        controller.removeCancelable(mods);
        controller.removeCancelable(readiness);
        QCOMPARE(controller.busySummary(), QString("微软登录"));
        // 重复注销同一 id 不会影响其他任务。
        controller.removeCancelable(download);
        QCOMPARE(controller.busySummary(), QString("微软登录"));
        controller.removeCancelable(auth);
        QCOMPARE(controller.busySummary(), QString());
        QCOMPARE(controller.hasActiveTasks(), false);
        QVERIFY(!controller.quitDescription().contains("以下任务正在进行"));

        // 游戏运行中：说明游戏会继续运行。
        controller.setGameRunningProvider([] { return true; });
        QVERIFY(controller.quitDescription().contains("游戏正在运行"));
        QVERIFY(controller.quitDescription().contains("游戏会继续运行"));
        controller.setGameRunningProvider([] { return false; });
        QVERIFY(!controller.quitDescription().contains("游戏正在运行"));
    }

    // confirmClose：先取消全部任务 → detach 游戏 → 发出退出信号；重复 confirm 幂等。
    void confirmCloseCancelsDetachesAndQuitsOnce()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        std::vector<int> order;
        int detachCalls = 0;
        controller.setDetachHandler([&] { ++detachCalls; order.push_back(90); });
        controller.setGameRunningProvider([&] { return detachCalls == 0; });
        QString firstId;
        QString secondId;
        firstId = controller.registerCancelable("auth", QString(), [&] {
            order.push_back(1);
            controller.removeCancelable(firstId);
        });
        secondId = controller.registerCancelable("launch", QString(), [&] {
            order.push_back(2);
            controller.removeCancelable(secondId);
        });
        QSignalSpy quitSpy(&controller, &AppController::quitRequested);
        QSignalSpy confirmedSpy(&controller, &AppController::closeConfirmed);
        QSignalSpy quittingSpy(&controller, &AppController::quittingChanged);
        QObject::connect(&controller, &AppController::quitRequested, [&] { order.push_back(99); });

        controller.requestClose();
        QCOMPARE(controller.quitDialogVisible(), true);
        controller.confirmClose();

        QCOMPARE(controller.quitting(), true);
        QCOMPARE(controller.canQuit(), false);
        QCOMPARE(controller.property("canQuit").toBool(), false);
        QCOMPARE(controller.quitDialogVisible(), false);
        QCOMPARE(order,
                 (std::vector<int>{1, 2, 90, 99}));
        QCOMPARE(detachCalls, 1);
        QCOMPARE(quitSpy.count(), 1);
        QCOMPARE(confirmedSpy.count(), 1);
        QCOMPARE(quittingSpy.count(), 1);
        QCOMPARE(controller.activeTaskCount(), 0);

        // 重复 confirmClose 幂等：不再取消、detach 或发退出信号。
        controller.confirmClose();
        controller.confirmClose();
        QCOMPARE(detachCalls, 1);
        QCOMPARE(quitSpy.count(), 1);
        QCOMPARE(confirmedSpy.count(), 1);
        QCOMPARE(order, (std::vector<int>{1, 2, 90, 99}));

        // 退出中取消关闭无效。
        controller.cancelClose();
        QCOMPARE(controller.quitting(), true);
        QCOMPARE(controller.quitDialogVisible(), false);
    }

    // 任务在取消后自行结束并注销：等待会持续到它注销，但总时长有界。
    void cooperativeTaskIsAwaitedUntilItUnregisters()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        QString taskId;
        taskId = controller.registerCancelable("readiness", QString(), [&] {
            // 取消回调不直接注销：模拟后台任务在约 120 ms 后自行收尾并注销。
            QTimer::singleShot(120, &controller, [&controller, taskId] {
                controller.removeCancelable(taskId);
            });
        });
        QElapsedTimer elapsed;
        elapsed.start();
        controller.confirmClose();
        const qint64 used = elapsed.elapsed();
        QVERIFY2(used >= 80, qPrintable(QString("退出等待没有等任务收尾：%1 ms").arg(used)));
        QVERIFY2(used < 1500, qPrintable(QString("退出等待超出 1.5 s：%1 ms").arg(used)));
        QCOMPARE(controller.activeTaskCount(), 0);
        QCOMPARE(controller.quitting(), true);
    }

    // 阻塞的后台任务（条件变量等待）被取消后在有界时间内结束，confirmClose 不冻结。
    void blockingTaskIsCancelledAndFinishesWithinBound()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        std::atomic_bool release{false};
        std::atomic_bool workerStarted{false};
        std::atomic_bool workerFinished{false};
        std::mutex mutex;
        std::condition_variable cv;
        QString taskId;
        taskId = controller.registerCancelable("launch", QString(), [&] {
            release.store(true);
            cv.notify_all();
        });
        std::thread worker([&] {
            workerStarted.store(true);
            std::unique_lock<std::mutex> lock(mutex);
            cv.wait_for(lock, std::chrono::seconds(10), [&] { return release.load(); });
            QMetaObject::invokeMethod(&controller, [&controller, taskId] {
                controller.removeCancelable(taskId);
            }, Qt::QueuedConnection);
            workerFinished.store(true);
        });
        QVERIFY(waitForFlag(workerStarted));

        QElapsedTimer elapsed;
        elapsed.start();
        controller.confirmClose();
        const qint64 used = elapsed.elapsed();
        worker.join();
        QVERIFY(workerFinished.load());
        QVERIFY2(used < 1000, qPrintable(QString("取消阻塞任务耗时过长：%1 ms").arg(used)));
        QCOMPARE(controller.activeTaskCount(), 0);
        QCOMPARE(controller.quitting(), true);
    }

    // 无法取消且永不注销的任务：等待到 1.5 s 上限后走强制退出兜底（先 detach）。
    void unresponsiveTaskHitsBoundedForceExitFallback()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        QCOMPARE(controller.quitWaitTimeoutMs(), 1500);
        std::vector<int> order;
        controller.setDetachHandler([&] { order.push_back(90); });
        controller.setForceExitHandler([&] { order.push_back(91); });
        QObject::connect(&controller, &AppController::quitRequested, [&] { order.push_back(99); });
        int cancelCalls = 0;
        controller.registerCancelable("download", "1.20.1", [&] { ++cancelCalls; });

        QElapsedTimer elapsed;
        elapsed.start();
        controller.confirmClose();
        const qint64 used = elapsed.elapsed();
        // 总等待有界：不少于接近 1.5 s 的等待，但绝不超过 1.5 s 加少量调度开销。
        QVERIFY2(used >= 1300, qPrintable(QString("没有等待到 1.5 s 上限：%1 ms").arg(used)));
        QVERIFY2(used < 2200, qPrintable(QString("兜底退出耗时超出上限：%1 ms").arg(used)));
        QCOMPARE(cancelCalls, 1);
        QCOMPARE(order, (std::vector<int>{90, 91, 99}));
        // 兜底触发时任务仍未结束，摘要仍反映它。
        QCOMPARE(controller.activeTaskCount(), 1);
        QVERIFY(controller.busySummary().contains("下载或安装"));
    }

    // 退出中忽略 Restore / 重新显示窗口；窗口动作始终只保留一个可见顶层窗口。
    void restoreIsIgnoredWhileQuittingAndOnlyOneWindowIsVisible()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        QWindow mainWindow;
        mainWindow.resize(320, 200);
        mainWindow.show();
        QWidget classicWindow;
        classicWindow.resize(320, 200);
        classicWindow.show();
        controller.setMainWindow(&mainWindow);
        controller.setClassicWindow(&classicWindow);

        // 初始：QML 主窗口可见，经典 Home 隐藏。
        classicWindow.hide();
        QTest::qWait(20);
        QVERIFY(mainWindow.isVisible());
        QVERIFY(!classicWindow.isVisible());
        QCOMPARE(controller.classicWindowVisible(), false);

        // 打开经典 Home：隐藏 QML 窗口，只保留一个可见顶层窗口。
        controller.showClassic();
        QTest::qWait(20);
        QVERIFY(classicWindow.isVisible());
        QVERIFY(!mainWindow.isVisible());
        QCOMPARE(controller.classicWindowVisible(), true);
        QCOMPARE(controller.property("classicWindowVisible").toBool(), true);

        // 关闭经典 Home 返回 QML：经典窗口隐藏，QML 窗口恢复可见。
        controller.hideClassic();
        QTest::qWait(20);
        QVERIFY(mainWindow.isVisible());
        QVERIFY(!classicWindow.isVisible());

        // 窗口策略 HideUntilExit：游戏开始运行后隐藏当前可见窗口，游戏结束恢复。
        controller.showClassic();
        QTest::qWait(20);
        WindowPolicy policy(WindowPreference::HideUntilExit);
        policy.setIntentHandler([&controller](WindowIntent intent) { controller.handleWindowIntent(intent); });
        policy.launchStarting();
        policy.launchSucceeded();
        QTest::qWait(20);
        QVERIFY(!classicWindow.isVisible());
        QVERIFY(!mainWindow.isVisible());
        policy.gameEnded();
        QTest::qWait(20);
        QVERIFY(classicWindow.isVisible());
        QVERIFY(!mainWindow.isVisible());

        // 再次隐藏后进入退出流程：迟到/并发的 Restore 与显示窗口请求一律忽略。
        policy.launchStarting();
        policy.launchSucceeded();
        QTest::qWait(20);
        QVERIFY(!classicWindow.isVisible());
        controller.confirmClose();
        QCOMPARE(controller.quitting(), true);
        controller.restoreActive();
        controller.handleWindowIntent(WindowIntent::Restore);
        controller.showClassic();
        QCoreApplication::processEvents();
        QVERIFY(!classicWindow.isVisible());
        QVERIFY(!mainWindow.isVisible());
    }

    // 窗口策略 Quit：先 detach 游戏再退出，不弹确认框；重复调用幂等。
    void quitIntentDetachesBeforeQuittingWithoutDialog()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        std::vector<int> order;
        controller.setDetachHandler([&] { order.push_back(90); });
        controller.setGameRunningProvider([&] { return true; });
        QObject::connect(&controller, &AppController::quitRequested, [&] { order.push_back(99); });
        QSignalSpy quitSpy(&controller, &AppController::quitRequested);

        WindowPolicy policy(WindowPreference::QuitOnSuccess);
        policy.setIntentHandler([&controller](WindowIntent intent) { controller.handleWindowIntent(intent); });
        policy.launchStarting();
        policy.launchSucceeded();
        QCOMPARE(controller.quitDialogVisible(), false);
        QCOMPARE(controller.quitting(), true);
        QCOMPARE(order, (std::vector<int>{90, 99}));
        QCOMPARE(quitSpy.count(), 1);

        // 游戏结束后的迟到 Restore（Quit 模式本应无）与再次 Quit 均不重复执行。
        policy.gameEnded();
        controller.handleWindowIntent(WindowIntent::Quit);
        QCOMPARE(order, (std::vector<int>{90, 99}));
        QCOMPARE(quitSpy.count(), 1);
        // Keep 意图不执行任何动作（在独立控制器上验证）。
        AppController keepController(dir.path() + "/keep-quit.json");
        int keepDetach = 0;
        keepController.setDetachHandler([&] { ++keepDetach; });
        keepController.handleWindowIntent(WindowIntent::Keep);
        QCOMPARE(keepDetach, 0);
        QCOMPARE(keepController.quitting(), false);
    }

    // 关闭时确认开关：默认开启；关闭后 requestClose 直接走确认退出；设置持久化到 quit.json。
    void confirmOnCloseSwitchIsPersistedAndSkipsDialog()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/nested/quit.json";
        {
            AppController controller(path);
            QCOMPARE(controller.confirmOnClose(), true);
            QCOMPARE(controller.property("confirmOnClose").toBool(), true);
            QSignalSpy changed(&controller, &AppController::confirmOnCloseChanged);
            controller.setConfirmOnClose(false);
            QCOMPARE(changed.count(), 1);
            controller.setConfirmOnClose(false);
            QCOMPARE(changed.count(), 1);
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QJsonObject saved = QJsonDocument::fromJson(file.readAll()).object();
            QCOMPARE(saved.value("confirmOnClose").toBool(true), false);
        }
        {
            // 重新创建后读回保存值。
            AppController controller(path);
            QCOMPARE(controller.confirmOnClose(), false);
            int cancelled = 0;
            QString taskId;
            taskId = controller.registerCancelable("auth", QString(), [&] {
                ++cancelled;
                controller.removeCancelable(taskId);
            });
            QSignalSpy quitSpy(&controller, &AppController::quitRequested);
            QSignalSpy dialogSpy(&controller, &AppController::quitDialogVisibleChanged);
            // 开关关闭：requestClose 不再显示确认框，直接取消任务、detach 并退出。
            controller.requestClose();
            QCOMPARE(controller.quitDialogVisible(), false);
            QCOMPARE(controller.quitting(), true);
            QCOMPARE(cancelled, 1);
            QCOMPARE(quitSpy.count(), 1);
            QCOMPARE(dialogSpy.count(), 0);
        }
        {
            // 重新打开开关并读回；损坏文件回落到默认开启。
            AppController controller(path);
            controller.setConfirmOnClose(true);
            QCOMPARE(controller.confirmOnClose(), true);
        }
        {
            AppController controller(path);
            QCOMPARE(controller.confirmOnClose(), true);
        }
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write("not-json") > 0);
            file.close();
            AppController controller(path);
            QCOMPARE(controller.confirmOnClose(), true);
        }
        {
            // 没有 QML 确认对话框时（QML 加载失败/测量入口），requestClose 也直接确认退出。
            AppController controller(dir.path() + "/no-dialog/quit.json");
            controller.setQuitDialogAvailable(false);
            QSignalSpy quitSpy(&controller, &AppController::quitRequested);
            controller.requestClose();
            QCOMPARE(controller.quitDialogVisible(), false);
            QCOMPARE(controller.quitting(), true);
            QCOMPARE(quitSpy.count(), 1);
        }
    }

    // 退出过程中新登记的任务立即取消，不拖长退出等待。
    void taskRegisteredWhileQuittingIsCancelledImmediately()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        int lateCancelled = 0;
        QString authId;
        QString lateId;
        authId = controller.registerCancelable("auth", QString(), [&] {
            // 在取消回调里才登记的新任务（模拟退出期间启动的新工作）：登记即被取消。
            lateId = controller.registerCancelable("mods", QString(), [&] { ++lateCancelled; });
            // 该任务已被同步取消，这里直接注销它；原任务也在取消后完成注销。
            controller.removeCancelable(lateId);
            controller.removeCancelable(authId);
        });
        QElapsedTimer elapsed;
        elapsed.start();
        controller.confirmClose();
        QVERIFY(elapsed.elapsed() < 500);
        QCOMPARE(lateCancelled, 1);
        QCOMPARE(controller.activeTaskCount(), 0);
    }

    // 引导登录（浏览器环回回调等待）在关闭确认时被取消并快速结束，分类为 Cancelled。
    void authCallbackWaitIsCancelledByConfirmClose()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        auto callback = std::make_shared<BlockingCallback>();
        MicrosoftAuth auth;
        MicrosoftAppConfig config;
        config.clientId = "test-client-id";
        auth.setConfig(config);
        auth.setHttp([](const AuthRequest &, AuthResponse *) { return false; });
        auth.setBrowser([](const QUrl &) { return true; });
        auth.setCallbackFactory([callback](QString *) -> std::shared_ptr<AuthCallback> { return callback; });

        std::atomic_bool done{false};
        MicrosoftAuthResult result;
        QString taskId;
        std::thread worker([&] {
            result = auth.signIn(MicrosoftAuthMode::Auto);
            QMetaObject::invokeMethod(&controller, [&controller, taskId] {
                controller.removeCancelable(taskId);
            }, Qt::QueuedConnection);
            done.store(true);
        });
        QVERIFY(waitForFlag(callback->started));
        taskId = controller.registerCancelable("auth", "首次运行引导", [&] { auth.cancel(); });
        QVERIFY(controller.busySummary().contains("微软登录"));
        QCOMPARE(controller.busySummary(), QString("微软登录（首次运行引导）"));

        QElapsedTimer elapsed;
        elapsed.start();
        controller.confirmClose();
        const qint64 used = elapsed.elapsed();
        worker.join();
        QVERIFY(done.load());
        QVERIFY2(used < 1000, qPrintable(QString("等待登录取消耗时过长：%1 ms").arg(used)));
        QCOMPARE(controller.activeTaskCount(), 0);
        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(auth.cancelled());
    }

    // 引导登录（设备码轮询）在关闭确认时及时退出：授权一直 pending，但取消后不再等轮询。
    void deviceCodePollingIsCancelledByConfirmClose()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        MicrosoftAuth auth;
        MicrosoftAppConfig config;
        config.clientId = "test-client-id";
        auth.setConfig(config);
        auth.setBrowser([](const QUrl &) { return true; });
        auth.setHttp([](const AuthRequest &request, AuthResponse *response) {
            if (request.url.path().endsWith("/devicecode")) {
                *response = jsonResponse(200, QJsonObject{
                    {"device_code", "fake-device-code"},
                    {"user_code", "FAKE-CODE"},
                    {"verification_uri", "https://www.microsoft.com/link"},
                    {"expires_in", 600},
                    {"interval", 1}});
                return true;
            }
            if (request.url.path().endsWith("/oauth2/v2.0/token")) {
                *response = jsonResponse(400, QJsonObject{{"error", "authorization_pending"}});
                return true;
            }
            response->error = "unexpected request";
            return false;
        });
        std::atomic_bool deviceCodeShown{false};
        auth.setDeviceCodeHandler([&](const QString &code, const QUrl &, int) {
            if (code == "FAKE-CODE") deviceCodeShown.store(true);
        });

        std::atomic_bool done{false};
        MicrosoftAuthResult result;
        QString taskId;
        std::thread worker([&] {
            result = auth.signIn(MicrosoftAuthMode::DeviceCode);
            QMetaObject::invokeMethod(&controller, [&controller, taskId] {
                controller.removeCancelable(taskId);
            }, Qt::QueuedConnection);
            done.store(true);
        });
        QVERIFY(waitForFlag(deviceCodeShown));
        taskId = controller.registerCancelable("auth", QString(), [&] { auth.cancel(); });
        QCOMPARE(controller.busySummary(), QString("微软登录"));

        QElapsedTimer elapsed;
        elapsed.start();
        controller.confirmClose();
        const qint64 used = elapsed.elapsed();
        worker.join();
        QVERIFY(done.load());
        // 轮询间隔 1 s，但取消检查每 100 ms 一次：应在远小于 1.5 s 内结束。
        QVERIFY2(used < 1200, qPrintable(QString("设备码轮询取消耗时过长：%1 ms").arg(used)));
        QCOMPARE(controller.activeTaskCount(), 0);
        QCOMPARE(result.failure, MicrosoftAuthFailure::Cancelled);
        QVERIFY(auth.cancelled());
    }
    // QML 主窗口关闭走统一确认流程：Main.qml 的 onClosing 拦截并调用 requestClose()，
    // 独立 QuitConfirmDialog 显示 AppController 提供的说明与按钮；取消保留窗口与任务，
    // 确认后取消任务、detach 游戏并退出。
    void qmlMainWindowCloseShowsQuitConfirmDialog()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        controller.setPersistConfirmOnClose(false);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("needsOnboarding", false);
        engine.rootContext()->setContextProperty("app", &controller);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
        QObject *root = engine.rootObjects().first();
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        QObject *dialog = root->findChild<QObject *>("quitConfirmDialog");
        QVERIFY(dialog);
        QCOMPARE(dialog->property("title").toString(), QString("退出启动器"));
        QCOMPARE(dialog->property("visible").toBool(), false);

        int cancelled = 0;
        QString taskId;
        taskId = controller.registerCancelable("download", "1.20.1", [&] {
            ++cancelled;
            controller.removeCancelable(taskId);
        });
        int detached = 0;
        controller.setDetachHandler([&] { ++detached; });
        QSignalSpy quitSpy(&controller, &AppController::quitRequested);

        // 点窗口关闭：onClosing 拦截并调用 requestClose()，不直接退出。
        window->close();
        QTRY_COMPARE(controller.quitDialogVisible(), true);
        QCOMPARE(controller.quitting(), false);
        QCOMPARE(quitSpy.count(), 0);
        QTRY_VERIFY(dialog->property("visible").toBool());
        QObject *description = root->findChild<QObject *>("quitDescriptionLabel");
        QVERIFY(description);
        QTRY_VERIFY(description->property("text").toString().contains("下载或安装（1.20.1）"));
        QVERIFY(description->property("text").toString().contains("确定要退出启动器吗？"));
        QVERIFY(description->property("text").toString().contains("已下载的部分会保留"));
        QObject *confirmButton = root->findChild<QObject *>("quitConfirmButton");
        QObject *cancelButton = root->findChild<QObject *>("quitCancelButton");
        QVERIFY(confirmButton && cancelButton);
        QCOMPARE(confirmButton->property("text").toString(), QString("退出启动器"));
        QCOMPARE(cancelButton->property("text").toString(), QString("取消"));

        // 「取消」：确认框关闭，任务继续，窗口保留。
        QMetaObject::invokeMethod(cancelButton, "clicked");
        QTRY_COMPARE(controller.quitDialogVisible(), false);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(controller.quitting(), false);
        QCOMPARE(cancelled, 0);
        QCOMPARE(controller.activeTaskCount(), 1);
        QVERIFY(window->isVisible());

        // 再次关闭并点击「退出启动器」：取消任务、detach 游戏并退出。
        window->close();
        QTRY_COMPARE(controller.quitDialogVisible(), true);
        QMetaObject::invokeMethod(confirmButton, "clicked");
        QTRY_COMPARE(controller.quitting(), true);
        QCOMPARE(cancelled, 1);
        QCOMPARE(detached, 1);
        QCOMPARE(quitSpy.count(), 1);
        QCOMPARE(controller.activeTaskCount(), 0);
        QTRY_COMPARE(controller.quitDialogVisible(), false);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // 退出流程开始后关闭窗口应被接受：不再弹确认、不再拦截。
        window->close();
        QCoreApplication::processEvents();
        QCOMPARE(controller.quitDialogVisible(), false);
        QCOMPARE(quitSpy.count(), 1);
    }

    // 关闭确认开关关闭时，QML 主窗口关闭（onClosing）直接走确认退出：不显示确认框、取消任务、
    // detach 并退出。验证从 onClosing 同步进入 confirmClose 的重入路径。
    void qmlMainWindowCloseSkipsDialogWhenConfirmationDisabled()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController controller(dir.path() + "/quit.json");
        controller.setPersistConfirmOnClose(false);
        controller.setConfirmOnClose(false);
        controller.setGameRunningProvider([] { return true; });
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("needsOnboarding", false);
        engine.rootContext()->setContextProperty("app", &controller);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
        QObject *root = engine.rootObjects().first();
        auto *window = qobject_cast<QWindow *>(root);
        QVERIFY(window);
        QObject *dialog = root->findChild<QObject *>("quitConfirmDialog");
        QVERIFY(dialog);

        int cancelled = 0;
        QString taskId;
        taskId = controller.registerCancelable("auth", QString(), [&] {
            ++cancelled;
            controller.removeCancelable(taskId);
        });
        int detached = 0;
        controller.setDetachHandler([&] { ++detached; });
        QSignalSpy quitSpy(&controller, &AppController::quitRequested);

        window->close();
        QTRY_COMPARE(controller.quitting(), true);
        QCOMPARE(controller.quitDialogVisible(), false);
        QCOMPARE(dialog->property("visible").toBool(), false);
        QCOMPARE(cancelled, 1);
        QCOMPARE(detached, 1);
        QCOMPARE(quitSpy.count(), 1);
        QCOMPARE(controller.activeTaskCount(), 0);
    }
};

int main(int argc, char **argv)
{
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    qputenv("XDG_CONFIG_HOME", (userHome.path() + "/config").toUtf8());
    QApplication app(argc, argv);
    QuitTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_quit.moc"
