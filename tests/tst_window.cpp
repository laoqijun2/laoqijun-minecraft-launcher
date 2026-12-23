#include "windowpolicy.h"

#include <QtTest>
#include <QTemporaryDir>

namespace {
QString intentName(WindowIntent intent)
{
    switch (intent) {
    case WindowIntent::Keep: return QStringLiteral("Keep");
    case WindowIntent::Hide: return QStringLiteral("Hide");
    case WindowIntent::Restore: return QStringLiteral("Restore");
    case WindowIntent::Quit: return QStringLiteral("Quit");
    }
    return QStringLiteral("未知意图");
}

// 意图接缝的测试实现：只记录意图序列，不执行任何窗口动作，也不退出进程。
struct Recorder {
    QVector<WindowIntent> intents;

    void attach(WindowPolicy &policy)
    {
        policy.setIntentHandler([this](WindowIntent intent) { intents.append(intent); });
    }

    QStringList names() const
    {
        QStringList list;
        for (const auto intent : intents) list << intentName(intent);
        return list;
    }

    bool contains(WindowIntent intent) const { return intents.contains(intent); }
};

const QVector<WindowPreference> allPreferences{
    WindowPreference::Keep,
    WindowPreference::HideUntilExit,
    WindowPreference::QuitOnSuccess,
};
}

class WindowTests : public QObject {
    Q_OBJECT

private slots:
    void processCreationAloneKeepsTheWindowForEveryPreference()
    {
        // 只有 Java 进程创建信号时，三种偏好都保留窗口，直到取得游戏已开始运行的信号。
        for (const auto preference : allPreferences) {
            WindowPolicy policy(preference);
            Recorder recorder;
            recorder.attach(policy);
            policy.launchStarting();
            QCOMPARE(recorder.names(), QStringList{QStringLiteral("Keep")});
        }
    }

    void keepPreferenceNeverChangesTheWindow()
    {
        WindowPolicy policy(WindowPreference::Keep);
        Recorder recorder;
        recorder.attach(policy);
        policy.launchStarting();
        policy.launchSucceeded();
        policy.gameEnded();
        QCOMPARE(recorder.names(),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Keep"), QStringLiteral("Keep")}));
    }

    void hidePreferenceHidesOnlyAfterTheRunSignalThenRestores()
    {
        WindowPolicy policy(WindowPreference::HideUntilExit);
        Recorder recorder;
        recorder.attach(policy);
        policy.launchStarting();
        QCOMPARE(recorder.names(), QStringList{QStringLiteral("Keep")});
        policy.launchSucceeded();
        policy.gameEnded();
        QCOMPARE(recorder.names(),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Hide"), QStringLiteral("Restore")}));
    }

    void quitPreferenceQuitsOnlyAfterTheRunSignalAndStaysQuit()
    {
        WindowPolicy policy(WindowPreference::QuitOnSuccess);
        Recorder recorder;
        recorder.attach(policy);
        policy.launchStarting();
        QCOMPARE(recorder.names(), QStringList{QStringLiteral("Keep")});
        policy.launchSucceeded();
        policy.gameEnded();
        QCOMPARE(recorder.names(),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Quit"), QStringLiteral("Keep")}));
        QVERIFY(!recorder.contains(WindowIntent::Restore));
        QVERIFY(!recorder.contains(WindowIntent::Hide));
    }

    void preSuccessFailureKeepsTheWindowForEveryPreference()
    {
        // 启动成功前退出（含提前退出）时，三种偏好都保留可操作的窗口。
        for (const auto preference : allPreferences) {
            WindowPolicy policy(preference);
            Recorder recorder;
            recorder.attach(policy);
            policy.launchStarting();
            policy.launchFailed();
            QCOMPARE(recorder.names(), (QStringList{QStringLiteral("Keep"), QStringLiteral("Keep")}));
            QVERIFY(!recorder.contains(WindowIntent::Hide));
            QVERIFY(!recorder.contains(WindowIntent::Quit));
            QVERIFY(!recorder.contains(WindowIntent::Restore));
        }
    }

    void hidePreferenceRestoresOnlyOnce()
    {
        WindowPolicy policy(WindowPreference::HideUntilExit);
        Recorder recorder;
        recorder.attach(policy);
        policy.launchStarting();
        policy.launchSucceeded();
        policy.gameEnded();
        policy.gameEnded();
        QCOMPARE(recorder.names(),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Hide"), QStringLiteral("Restore"),
                              QStringLiteral("Keep")}));
    }

    void preferenceChangeAppliesToTheNextLaunch()
    {
        WindowPolicy policy;
        Recorder recorder;
        recorder.attach(policy);
        QCOMPARE(policy.preference(), WindowPreference::Keep);
        policy.setPreference(WindowPreference::HideUntilExit);
        policy.launchStarting();
        policy.launchSucceeded();
        QCOMPARE(recorder.names(), (QStringList{QStringLiteral("Keep"), QStringLiteral("Hide")}));
    }

    void activeFailureAfterHidingRestoresTheWindow()
    {
        // 防御路径：窗口已隐藏后仍收到失败信号时，恢复可操作窗口。
        WindowPolicy policy(WindowPreference::HideUntilExit);
        Recorder recorder;
        recorder.attach(policy);
        policy.launchStarting();
        policy.launchSucceeded();
        policy.launchFailed();
        QCOMPARE(recorder.names(),
                 (QStringList{QStringLiteral("Keep"), QStringLiteral("Hide"), QStringLiteral("Restore")}));
    }

    void windowPreferenceRoundTripsThroughTheSettingsFile()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("window.json");
        {
            WindowSettings settings(path);
            QCOMPARE(settings.preference(), WindowPreference::Keep);
            QVERIFY(settings.save(WindowPreference::HideUntilExit));
        }
        {
            WindowSettings reloaded(path);
            QCOMPARE(reloaded.preference(), WindowPreference::HideUntilExit);
            QVERIFY(reloaded.save(WindowPreference::QuitOnSuccess));
        }
        WindowSettings again(path);
        QCOMPARE(again.preference(), WindowPreference::QuitOnSuccess);
    }

    void unknownOrBrokenSettingsFallBackToKeep()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QFile broken(temp.filePath("window.json"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("{不是 JSON");
        broken.close();
        WindowSettings settings(temp.filePath("window.json"));
        QCOMPARE(settings.preference(), WindowPreference::Keep);

        QFile unknown(temp.filePath("other.json"));
        QVERIFY(unknown.open(QIODevice::WriteOnly));
        unknown.write(R"({"schema":1,"preference":"HideUntilExit"})");
        unknown.close();
        WindowSettings other(temp.filePath("other.json"));
        QCOMPARE(other.preference(), WindowPreference::Keep);
    }

    void settingsFileStaysInTheIsolatedApplicationData()
    {
        WindowSettings settings;
        const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY(!base.isEmpty());
        QCOMPARE(QFileInfo(settings.filePath()).absolutePath(), base);
        // main() 把 HOME/XDG_DATA_HOME 指向临时目录，测试不会写入真实用户目录。
        QVERIFY2(settings.filePath().startsWith(qEnvironmentVariable("XDG_DATA_HOME")),
                 qPrintable(settings.filePath()));
    }
};

int main(int argc, char **argv)
{
    // 设置文件写在应用数据目录：把 HOME 与 XDG_DATA_HOME 指向临时目录以隔离测试。
    static QTemporaryDir userHome;
    qputenv("HOME", userHome.path().toUtf8());
    qputenv("XDG_DATA_HOME", (userHome.path() + "/share").toUtf8());
    QCoreApplication app(argc, argv);
    WindowTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "tst_window.moc"
