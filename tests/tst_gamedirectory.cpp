#include "gamedirectorycontroller.h"
#include "instances.h"

#include <QTemporaryDir>
#include <QtTest>

class TestGameDirectory : public QObject {
    Q_OBJECT
private slots:
    void noWritesBeforeConfirmationAndBlockDuringPlay()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto index = temp.filePath("instances.json");
        const auto destination = temp.filePath("我的游戏");
        bool running = true;
        GameDirectoryController controller(index);
        controller.setBusyCheck([&running] { return running; });
        QSignalSpy requested(&controller, &GameDirectoryController::changeRequested);
        QSignalSpy switched(&controller, &GameDirectoryController::directoryChanged);
        controller.requestChange();
        QCOMPARE(requested.size(), 1);
        QCOMPARE(controller.path(), temp.filePath("game"));
        QVERIFY(!QFile::exists(index));
        QVERIFY(!controller.confirm(destination));
        QVERIFY(!controller.error().isEmpty());
        QVERIFY(!QFile::exists(destination));
        running = false;
        QVERIFY(!controller.confirm("versions/1.20.1"));
        QVERIFY(controller.confirm(destination));
        QVERIFY(controller.busy());
        QVERIFY(!controller.confirm(temp.filePath("another")));
        QTRY_COMPARE(switched.size(), 1);
        QVERIFY(!controller.busy());
        QVERIFY(controller.error().isEmpty());
        QCOMPARE(controller.path(), destination);
        QCOMPARE(GameDirectoryController(index).path(), destination);
        QCOMPARE(InstanceStore(index).instancesRoot(), destination + "/instances");
    }

    void legacyRequiresConfirmationAndConflictKeepsOriginal()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto index = temp.filePath("instances.json");
        QVERIFY(QDir().mkpath(temp.filePath("instances/a/saves")));
        QVERIFY(QDir().mkpath(temp.filePath("other/versions")));
        GameDirectoryController controller(index);
        QVERIFY(controller.needsMigration());
        QSignalSpy switched(&controller, &GameDirectoryController::directoryChanged);
        QVERIFY(controller.confirm(temp.filePath("other")));
        QTRY_VERIFY(!controller.busy());
        QCOMPARE(switched.size(), 0);
        QVERIFY(!controller.error().isEmpty());
        QVERIFY(controller.needsMigration());
        QVERIFY(!QFile::exists(index));
        QVERIFY(controller.confirm(controller.path()));
        QTRY_COMPARE(switched.size(), 1);
        QVERIFY(!controller.needsMigration());
        QVERIFY(QFileInfo(temp.filePath("game/instances/a/saves")).isDir());
        QVERIFY(QFileInfo(temp.filePath("instances/a/saves")).isDir());
        QVERIFY(!GameDirectoryController(index).needsMigration());
    }
};

QTEST_GUILESS_MAIN(TestGameDirectory)
#include "tst_gamedirectory.moc"
