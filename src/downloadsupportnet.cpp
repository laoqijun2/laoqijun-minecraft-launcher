#include "downloadsupport.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <algorithm>

QNetworkAccessManager *sharedNetworkManager(const LauncherProxyConfig &config)
{
    struct Slot {
        QNetworkAccessManager *manager = nullptr;
        QString key;
        ~Slot() { delete manager; }
    };
    static thread_local Slot slot;
    const QString key = QString::number(static_cast<int>(config.mode)) + QLatin1Char('|')
        + config.host + QLatin1Char('|') + QString::number(config.port) + QLatin1Char('|')
        + config.user + QLatin1Char('|') + config.密码;
    if (!slot.manager) {
        slot.manager = new QNetworkAccessManager;
        applyLauncherProxy(config, slot.manager);
        slot.key = key;
    } else if (slot.key != key) {
        applyLauncherProxy(config, slot.manager);
        slot.manager->clearConnectionCache();
        slot.key = key;
    }
    return slot.manager;
}

QNetworkProxy LauncherProxyConfig::toNetworkProxy() const
{
    QNetworkProxy proxy;
    switch (mode) {
    case LauncherProxyMode::System:
        proxy.setType(QNetworkProxy::DefaultProxy);
        break;
    case LauncherProxyMode::Direct:
        proxy.setType(QNetworkProxy::NoProxy);
        break;
    case LauncherProxyMode::Http:
    case LauncherProxyMode::Socks5:
        proxy.setType(mode == LauncherProxyMode::Http ? QNetworkProxy::HttpProxy
                                                     : QNetworkProxy::Socks5Proxy);
        proxy.setHostName(host.trimmed());
        proxy.setPort(port);
        proxy.setUser(user);
        proxy.setPassword(密码);
        break;
    }
    return proxy;
}

LauncherProxyConfig effectiveProxyConfig()
{
    LauncherProxyConfig config = loadLauncherProxyConfig();
    if (config.mode != LauncherProxyMode::System) return config;

#if defined(Q_OS_LINUX)
    // Linux 下 KDE 的系统代理来自 ~/.config/kioslaverc；XDG_CONFIG_HOME 优先。
    const QString xdg = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
    const QString kioslaverc = xdg.isEmpty()
        ? QDir::home().filePath(QStringLiteral(".config/kioslaverc"))
        : QDir(xdg).filePath(QStringLiteral("kioslaverc"));
    QFile file(kioslaverc);
    if (file.open(QIODevice::ReadOnly)) {
        LauncherProxyConfig kde;
        if (parseKdeProxySettings(QString::fromUtf8(file.readAll()), &kde))
            return kde;
    }
#endif

    // 其余情况（或 KDE 未配置手动代理）交给 Qt 查询系统代理。
    const QNetworkProxyQuery query(QUrl(QStringLiteral("https://launchermeta.mojang.com/")));
    const auto proxies = QNetworkProxyFactory::systemProxyForQuery(query);
    for (const auto &proxy : proxies) {
        if (proxy.type() != QNetworkProxy::HttpProxy
            && proxy.type() != QNetworkProxy::Socks5Proxy) {
            continue;
        }
        if (proxy.hostName().isEmpty() || proxy.port() <= 0) continue;
        LauncherProxyConfig resolved;
        resolved.mode = proxy.type() == QNetworkProxy::Socks5Proxy
            ? LauncherProxyMode::Socks5 : LauncherProxyMode::Http;
        resolved.host = proxy.hostName();
        resolved.port = proxy.port();
        resolved.user = proxy.user();
        resolved.密码 = proxy.password();
        return resolved;
    }
    return config;
}

void applyLauncherProxy(const LauncherProxyConfig &config, QNetworkAccessManager *manager)
{
    if (!manager) return;
    if (config.mode == LauncherProxyMode::System) {
        manager->setProxy(QNetworkProxy(QNetworkProxy::DefaultProxy));
        return;
    }
    manager->setProxy(config.toNetworkProxy());
}

QVector<MirrorProbeResult> probeMirrorSources(int timeoutMs)
{
    struct ProbeTarget {
        DownloadSource source;
        QUrl url;
    };
    const QVector<ProbeTarget> targets{
        {DownloadSource::Official,
         QUrl(QStringLiteral("https://launchermeta.mojang.com/mc/game/version_manifest_v2.json"))},
        {DownloadSource::BmclApi,
         QUrl(QStringLiteral("https://bmclapi2.bangbang93.com/mc/game/version_manifest_v2.json"))},
    };
    const int timeout = timeoutMs > 0 ? timeoutMs : kDefaultProbeTimeoutMs;
    // 与文件下载/元数据取数共用线程局部 QNAM：探测复用已有连接，不再每次新建。
    QNetworkAccessManager *manager = sharedNetworkManager(effectiveProxyConfig());

    QVector<MirrorProbeResult> results;
    for (const auto &target : targets) {
        MirrorProbeResult result;
        result.source = target.source;
        QElapsedTimer timer;
        for (int attempt = 0; attempt < 2 && !result.ok; ++attempt) {
            timer.start();
            QUrl current = target.url;
            for (int hop = 0; hop <= kMaxProbeRedirects; ++hop) {
            QNetworkRequest request(current);
            request.setHeader(QNetworkRequest::UserAgentHeader,
                              QByteArrayLiteral("qt-minecraft-launcher/0.1"));
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                 QNetworkRequest::ManualRedirectPolicy);
            auto *reply = manager->get(request);
            QByteArray received;
            bool enough = false;
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::readyRead, reply, [&]() {
                received += reply->readAll();
                if (received.size() >= kProbeMinBytes) {
                    enough = true;
                    // 排队退出，避免 readyRead 早于 loop.exec() 时 quit() 丢失。
                    QMetaObject::invokeMethod(&loop, &QEventLoop::quit,
                                              Qt::QueuedConnection);
                }
            });
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QTimer guard;
            guard.setSingleShot(true);
            QObject::connect(&guard, &QTimer::timeout, reply, &QNetworkReply::abort);
            guard.start(timeout);
            if (!reply->isFinished()) loop.exec();
            guard.stop();
            received += reply->readAll();
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto failure = reply->error();
            const auto redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
            const auto replyUrl = reply->url();
            reply->deleteLater();

                if (enough && status >= 200 && status < 300) {
                    result.ok = true;
                    break;
                }
                if (status >= 300 && status < 400 && redirect.isValid()
                    && hop < kMaxProbeRedirects) {
                    current = replyUrl.resolved(redirect);
                    continue;
                }
                if (failure == QNetworkReply::NoError && status >= 200 && status < 300
                    && !received.isEmpty()) {
                    result.ok = true;
                }
                break;
            }
        }
        result.elapsedMs = static_cast<int>(timer.elapsed());
        results.append(result);
    }
    std::sort(results.begin(), results.end(), betterProbeResult);
    return results;
}

DownloadSource choosePreferredSource(const DownloadSourcePolicy &policy, bool useProbe)
{
    if (policy.locked() || !useProbe) return policy.preferred;
    auto results = loadMirrorProbeCache();
    if (results.isEmpty()) {
        results = probeMirrorSources();
        saveMirrorProbeCache(results);
    }
    for (const auto &result : results) {
        if (result.ok) return result.source;
    }
    return policy.preferred;
}
