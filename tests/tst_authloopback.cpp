#include "auth.h"

#include <QTcpSocket>
#include <QFuture>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <QtConcurrentRun>
#include <QtTest>

class TestAuthLoopback : public QObject {
    Q_OBJECT
private slots:
    void redirectUriMatchesLocalhostRegistration()
    {
        QString error;
        auto callback = authLoopbackCallback()(&error);
        QVERIFY2(callback, qPrintable(error));
        const auto uri = callback->redirectUri();
        QCOMPARE(uri.scheme(), QStringLiteral("http"));
        QCOMPARE(uri.host(), QStringLiteral("localhost"));
        QCOMPARE(uri.path(), QStringLiteral("/"));
        QVERIFY(uri.port() > 0);
        QVERIFY(uri.query().isEmpty());
        QVERIFY(!uri.toString().contains(QStringLiteral("127.0.0.1")));
        QVERIFY(!uri.toString().contains(QStringLiteral("/callback")));
    }

    void receivesAuthorizationCodeOnRootPath()
    {
        QString error;
        auto callback = authLoopbackCallback()(&error);
        QVERIFY2(callback, qPrintable(error));
        const auto uri = callback->redirectUri();
        // 回调对象与 wait() 必须在同一线程（与生产一致）；客户端连接放到后台线程。
        auto client = QtConcurrent::run([port = uri.port()] {
            QTcpSocket socket;
            socket.connectToHost(QStringLiteral("127.0.0.1"), port);
            if (!socket.waitForConnected(3000)) return false;
            socket.write("GET /?code=fake-code&state=fake-state HTTP/1.1\r\n"
                         "Host: localhost\r\nConnection: close\r\n\r\n");
            return socket.waitForBytesWritten(3000);
        });
        const auto result = callback->wait();
        QVERIFY(client.result());
        QVERIFY(result.ok());
        QCOMPARE(result.redirect.host(), QStringLiteral("localhost"));
        QCOMPARE(result.redirect.path(), QStringLiteral("/"));
        QCOMPARE(QUrlQuery(result.redirect).queryItemValue(QStringLiteral("code")),
                 QStringLiteral("fake-code"));
        QCOMPARE(QUrlQuery(result.redirect).queryItemValue(QStringLiteral("state")),
                 QStringLiteral("fake-state"));
    }
};

QTEST_GUILESS_MAIN(TestAuthLoopback)
#include "tst_authloopback.moc"
