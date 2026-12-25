#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

// QML 首页外壳的只读状态与动作入口。
// 所有状态从现有 C++ 核心（setup.json、账号/实例/凭据/下载源设置）读取，
// 不另存一份界面状态；动作只发出意图信号，由 main.cpp 驱动 Widgets 窗口与引导。
class HomeController : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool onboardingCompleted READ onboardingCompleted NOTIFY changed)
    Q_PROPERTY(QString statusText READ statusText NOTIFY changed)
    Q_PROPERTY(QString javaPath READ javaPath NOTIFY changed)
    Q_PROPERTY(QString javaVersion READ javaVersion NOTIFY changed)
    Q_PROPERTY(QString appearance READ appearance NOTIFY changed)
    Q_PROPERTY(QString colorScheme READ colorScheme NOTIFY changed)
    Q_PROPERTY(bool darkScheme READ darkScheme NOTIFY changed)
    Q_PROPERTY(int downloadSourceMode READ downloadSourceMode NOTIFY changed)
    Q_PROPERTY(QString downloadSourceName READ downloadSourceName NOTIFY changed)
    Q_PROPERTY(QString proxyName READ proxyName NOTIFY changed)
    Q_PROPERTY(QString accountName READ accountName NOTIFY changed)
    Q_PROPERTY(QString accountKind READ accountKind NOTIFY changed)
    Q_PROPERTY(QString credentialProtection READ credentialProtection NOTIFY changed)
    Q_PROPERTY(int instanceCount READ instanceCount NOTIFY changed)
    Q_PROPERTY(QStringList instanceNames READ instanceNames NOTIFY changed)

public:
    explicit HomeController(QObject *parent = nullptr);

    bool onboardingCompleted() const { return m_onboardingCompleted; }
    QString statusText() const { return m_statusText; }
    QString javaPath() const { return m_javaPath; }
    QString javaVersion() const { return m_javaVersion; }
    QString appearance() const { return m_appearance; }
    QString colorScheme() const { return m_colorScheme; }
    bool darkScheme() const { return m_darkScheme; }
    int downloadSourceMode() const { return m_downloadSourceMode; }
    QString downloadSourceName() const { return m_downloadSourceName; }
    QString proxyName() const { return m_proxyName; }
    QString accountName() const { return m_accountName; }
    QString accountKind() const { return m_accountKind; }
    QString credentialProtection() const { return m_credentialProtection; }
    int instanceCount() const { return m_instanceNames.size(); }
    QStringList instanceNames() const { return m_instanceNames; }

    // 从本地设置重新读取全部状态并发出 changed()。
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void enterHome();

    // 打开暂存的 Widgets「详细设置/经典界面」，不丢失任何现有功能。
    Q_INVOKABLE void openClassicHome();
    // 重新打开 Kirigami/QML 首次运行引导。
    Q_INVOKABLE void reopenOnboarding();

signals:
    void changed();
    void homeShown();
    void openClassicHomeRequested();
    void onboardingRequested();

private:
    bool m_onboardingCompleted = false;
    QString m_statusText;
    QString m_javaPath;
    QString m_javaVersion;
    QString m_appearance;
    QString m_colorScheme;
    bool m_darkScheme = false;
    int m_downloadSourceMode = 0;
    QString m_downloadSourceName;
    QString m_proxyName;
    QString m_accountName;
    QString m_accountKind;
    QString m_credentialProtection;
    QStringList m_instanceNames;
};
