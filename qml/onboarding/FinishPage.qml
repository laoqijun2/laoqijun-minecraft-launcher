import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

ColumnLayout {
    id: root
    property var controller: null
    property string title: qsTrId("home.onboarding.step.finish")
    signal configureJavaRequested()
    spacing: Kirigami.Units.largeSpacing

    readonly property string summary: {
        if (!root.controller)
            return qsTrId("home.onboarding.finish.noController")
        var appearanceNames = {
            system: qsTrId("home.onboarding.finish.appearance.system"),
            dark: qsTrId("home.onboarding.finish.appearance.dark"),
            light: qsTrId("home.onboarding.finish.appearance.light")
        }
        var sourceNames = [
            qsTrId("home.onboarding.finish.source.auto"),
            qsTrId("home.onboarding.finish.source.official"),
            qsTrId("home.onboarding.finish.source.bmcl")
        ]
        var proxyNames = [
            qsTrId("home.onboarding.download.proxy.system"),
            qsTrId("home.onboarding.download.proxy.direct"),
            qsTrId("home.onboarding.download.proxy.http"),
            qsTrId("home.onboarding.download.proxy.socks5")
        ]
        var appearance = appearanceNames[root.controller.appearance] || qsTrId("home.onboarding.finish.appearance.system")
        var source = sourceNames[root.controller.downloadSourceMode] || qsTrId("home.onboarding.finish.source.fallback")
        var proxy = proxyNames[root.controller.proxyMode] || qsTrId("home.onboarding.download.proxy.system")
        var java = root.controller.javaPath || qsTrId("home.onboarding.finish.java.unset")
        var login = root.controller.loggedIn ? qsTrId("home.onboarding.finish.login.signedIn") : qsTrId("home.onboarding.finish.login.signedOut")
        return Format.formatArgs(qsTrId("home.onboarding.finish.summary"), [
            java,
            root.controller.minMemoryMb,
            root.controller.maxMemoryMb,
            appearance,
            source,
            proxy,
            login
        ])
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: qsTrId("home.onboarding.finish.heading")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.finish.intro")
    }

    Kirigami.AbstractCard {
        id: summaryCard
        objectName: "summaryCard"
        Layout.fillWidth: true

        contentItem: ColumnLayout {
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                objectName: "summaryLabel"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.textColor
                text: root.summary
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.smallSpacing

        QQC2.Button {
            text: qsTrId("home.onboarding.finish.reconfigureJava")
            onClicked: root.configureJavaRequested()
        }
        Item { Layout.fillWidth: true }
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.finish.note")
    }

}