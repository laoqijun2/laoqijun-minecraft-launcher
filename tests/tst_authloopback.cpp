#include "auth.h"
#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFuture>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QtConcurrentRun>
#include <QtTest>

namespace {

QByteArray httpGet(quint16 port, const QByteArray &target)
{
    QTcpSocket socket;
    socket.connectToHost(QStringLiteral("127.0.0.1"), port);
    if (!socket.waitForConnected(3000)) return {};
    const QByteArray request = "GET " + target
        + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    if (socket.write(request) != request.size()) return {};
    if (!socket.waitForBytesWritten(3000)) return {};
    QByteArray response;
    while (socket.waitForReadyRead(3000))
        response += socket.readAll();
    response += socket.readAll();
    return response;
}

struct ParsedResponse {
    QByteArray statusLine;
    QByteArray headers;
    QByteArray body;
};

ParsedResponse parseResponse(const QByteArray &raw)
{
    ParsedResponse parsed;
    const qsizetype separator = raw.indexOf("\r\n\r\n");
    if (separator < 0) return parsed;
    const QByteArray head = raw.left(separator);
    const qsizetype lineEnd = head.indexOf("\r\n");
    parsed.statusLine = lineEnd >= 0 ? head.left(lineEnd) : head;
    parsed.headers = lineEnd >= 0 ? head.mid(lineEnd + 2) : QByteArray();
    parsed.body = raw.mid(separator + 4);
    return parsed;
}

} // namespace

class TestAuthLoopback : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();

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

    void callbackPageEscapesExternalLanguageAndPreservesStatus()
    {
        QVERIFY2(m_langTemp.isValid(), "无法创建临时语言目录");
        // 语言包故意带 HTML 注入片段：回调页必须只按纯文字展示，而不是执行它。
        qputenv("XDG_DATA_HOME", m_langTemp.path().toUtf8());
        const QString langDir = i18n::languageDirectory();
        QVERIFY2(langDir.startsWith(m_langTemp.path()), qPrintable(langDir));
        QVERIFY(QDir().mkpath(langDir));

        const QString successText = QStringLiteral("成功<script>alert(\"ok\")</script>&\"'");
        const QString invalidText = QStringLiteral("无效<img src=x onerror=alert(1)>&");
        const QByteArray langBytes = QStringLiteral(
            "accounts.authfetch.browser.success=%1\n"
            "accounts.authfetch.browser.invalid_callback=%2\n")
            .arg(successText, invalidText)
            .toUtf8();
        QVERIFY(writeFile(langDir + QStringLiteral("/xx.lang"), langBytes));
        QString languageError;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("xx"), &languageError),
                 qPrintable(languageError));
        i18n::initialize();
        QCOMPARE(i18n::text("accounts.authfetch.browser.success"), successText);

        QString error;
        // 非法回调路径单独起一个回调监听：服务端保持等待，读到 404 后取消，避免 300 秒超时。
        auto invalidCallback = authLoopbackCallback()(&error);
        QVERIFY2(invalidCallback, qPrintable(error));
        auto invalidClient = QtConcurrent::run([invalidCallback] {
            const QByteArray raw = httpGet(invalidCallback->redirectUri().port(), "/not-a-callback");
            invalidCallback->cancel();
            return raw;
        });
        const auto cancelled = invalidCallback->wait();
        QVERIFY(cancelled.cancelled);
        const QByteArray invalidRaw = invalidClient.result();

        // 真实回调路径：客户端在后台线程，wait() 在测试线程。
        auto callback = authLoopbackCallback()(&error);
        QVERIFY2(callback, qPrintable(error));
        const auto uri = callback->redirectUri();
        auto acceptedClient = QtConcurrent::run([port = uri.port()] {
            return httpGet(port, "/?code=fake-code&state=fake-state");
        });
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(&watchdog, &QTimer::timeout, [&callback] { callback->cancel(); });
        watchdog.start(10000);
        const auto result = callback->wait();
        watchdog.stop();
        QTRY_VERIFY_WITH_TIMEOUT(acceptedClient.isFinished(), 5000);
        QVERIFY(result.ok());
        QCOMPARE(result.redirect.host(), QStringLiteral("localhost"));
        QCOMPARE(result.redirect.path(), QStringLiteral("/"));
        QCOMPARE(QUrlQuery(result.redirect).queryItemValue(QStringLiteral("code")),
                 QStringLiteral("fake-code"));
        QCOMPARE(QUrlQuery(result.redirect).queryItemValue(QStringLiteral("state")),
                 QStringLiteral("fake-state"));

        const ParsedResponse invalid = parseResponse(invalidRaw);
        QCOMPARE(invalid.statusLine, QByteArrayLiteral("HTTP/1.1 404 Not Found"));
        QVERIFY2(invalid.headers.contains("Content-Type: text/html; charset=utf-8\r\n"),
                 invalid.headers.constData());
        QVERIFY2(invalid.headers.contains("X-Content-Type-Options: nosniff\r\n"),
                 invalid.headers.constData());
        QVERIFY2(invalid.headers.endsWith("Content-Length: "
                                          + QByteArray::number(invalid.body.size())),
                 invalid.headers.constData());
        QVERIFY(invalid.body.startsWith("<!DOCTYPE html>"));
        QVERIFY(invalid.body.contains("&lt;img src=x onerror=alert(1)&gt;&amp;"));
        QVERIFY(!invalid.body.contains("<img"));

        const ParsedResponse accepted = parseResponse(acceptedClient.result());
        QCOMPARE(accepted.statusLine, QByteArrayLiteral("HTTP/1.1 200 OK"));
        QVERIFY2(accepted.headers.contains("Content-Type: text/html; charset=utf-8\r\n"),
                 accepted.headers.constData());
        QVERIFY2(accepted.headers.contains("X-Content-Type-Options: nosniff\r\n"),
                 accepted.headers.constData());
        QVERIFY2(accepted.headers.endsWith("Content-Length: "
                                          + QByteArray::number(accepted.body.size())),
                 accepted.headers.constData());
        QVERIFY(accepted.body.startsWith("<!DOCTYPE html>"));
        QVERIFY(accepted.body.contains(
            "成功&lt;script&gt;alert(&quot;ok&quot;)&lt;/script&gt;&amp;&quot;&#39;"));
        QVERIFY(!accepted.body.contains("<script"));
    }

    // 内置中英回调用语必须是不含标签的纯文本：callbackPage() 把它按纯文字做 HTML 转义后
    // 套进固定外壳；若内置文案自带 <html><body>，转义后会原样露出 &lt;html&gt;。
    void builtinCallbackPageShowsPlainText()
    {
        QVERIFY2(m_langTemp.isValid(), "无法创建临时语言目录");
        qputenv("XDG_DATA_HOME", m_langTemp.path().toUtf8());

        const QStringList languages{QStringLiteral("zh_CN"), QStringLiteral("en_US")};
        for (const QString &language : languages) {
            QString languageError;
            QVERIFY2(i18n::selectLanguage(language, &languageError), qPrintable(languageError));

            const QString success = i18n::text("accounts.authfetch.browser.success");
            const QString invalid = i18n::text("accounts.authfetch.browser.invalid_callback");
            QVERIFY2(!success.isEmpty() && !invalid.isEmpty(),
                     qPrintable(QStringLiteral("内置回调文案为空：%1").arg(language)));
            QVERIFY2(!success.contains(QLatin1Char('<')) && !success.contains(QLatin1Char('>')),
                     qPrintable(QStringLiteral("内置 success 应为纯文本：%1").arg(success)));
            QVERIFY2(!invalid.contains(QLatin1Char('<')) && !invalid.contains(QLatin1Char('>')),
                     qPrintable(QStringLiteral("内置 invalid_callback 应为纯文本：%1").arg(invalid)));

            QString error;
            auto callback = authLoopbackCallback()(&error);
            QVERIFY2(callback, qPrintable(error));
            auto acceptedClient = QtConcurrent::run([port = callback->redirectUri().port()] {
                return httpGet(port, "/?code=fake-code&state=fake-state");
            });
            QTimer watchdog;
            watchdog.setSingleShot(true);
            QObject::connect(&watchdog, &QTimer::timeout, [&callback] { callback->cancel(); });
            watchdog.start(10000);
            const auto result = callback->wait();
            watchdog.stop();
            QTRY_VERIFY_WITH_TIMEOUT(acceptedClient.isFinished(), 5000);
            QVERIFY(result.ok());

            const ParsedResponse accepted = parseResponse(acceptedClient.result());
            QCOMPARE(accepted.statusLine, QByteArrayLiteral("HTTP/1.1 200 OK"));
            QVERIFY(accepted.body.startsWith("<!DOCTYPE html>"));
            const QString successHtml = success.toHtmlEscaped().replace(
                QLatin1Char('\''), QLatin1String("&#39;"));
            QVERIFY2(accepted.body.contains(successHtml.toUtf8()), accepted.body.constData());
            QVERIFY2(!accepted.body.contains("&lt;html"), accepted.body.constData());
            QVERIFY2(!accepted.body.contains("&lt;body"), accepted.body.constData());

            auto invalidCallback = authLoopbackCallback()(&error);
            QVERIFY2(invalidCallback, qPrintable(error));
            auto invalidClient = QtConcurrent::run([invalidCallback] {
                const QByteArray raw = httpGet(invalidCallback->redirectUri().port(), "/not-a-callback");
                invalidCallback->cancel();
                return raw;
            });
            const auto cancelled = invalidCallback->wait();
            QVERIFY(cancelled.cancelled);
            const ParsedResponse rejected = parseResponse(invalidClient.result());
            QCOMPARE(rejected.statusLine, QByteArrayLiteral("HTTP/1.1 404 Not Found"));
            const QString invalidHtml = invalid.toHtmlEscaped().replace(
                QLatin1Char('\''), QLatin1String("&#39;"));
            QVERIFY2(rejected.body.contains(invalidHtml.toUtf8()), rejected.body.constData());
            QVERIFY2(!rejected.body.contains("&lt;html"), rejected.body.constData());
            QVERIFY2(!rejected.body.contains("&lt;body"), rejected.body.constData());
        }

        QString languageError;
        QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &languageError), qPrintable(languageError));
    }

private:
    bool writeFile(const QString &path, const QByteArray &bytes)
    {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        return file.write(bytes) == bytes.size();
    }

    QByteArray m_savedXdgDataHome;
    bool m_hadXdgDataHome = false;
    QTemporaryDir m_langTemp;
};

void TestAuthLoopback::initTestCase()
{
    m_hadXdgDataHome = qEnvironmentVariableIsSet("XDG_DATA_HOME");
    m_savedXdgDataHome = qgetenv("XDG_DATA_HOME");
}

void TestAuthLoopback::cleanup()
{
    if (m_hadXdgDataHome)
        qputenv("XDG_DATA_HOME", m_savedXdgDataHome);
    else
        qunsetenv("XDG_DATA_HOME");
    i18n::initialize();
}

QTEST_GUILESS_MAIN(TestAuthLoopback)
#include "tst_authloopback.moc"
