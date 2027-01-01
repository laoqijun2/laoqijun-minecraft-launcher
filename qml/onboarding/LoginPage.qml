import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: qsTrId("home.onboarding.step.login")
    property int remainingSeconds: 0
    property string trackedCode: ""
    property int trackedExpiresIn: 0
    signal signInRequested()
    signal deviceCodeSignInRequested()
    signal skipRequested()
    spacing: Kirigami.Units.largeSpacing

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: qsTrId("home.common.signInMicrosoft")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.login.intro")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: root.controller && root.controller.loggedIn
              ? qsTrId("home.onboarding.login.status.signedIn")
              : qsTrId("home.onboarding.login.status.signedOut")
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.smallSpacing
        property bool pending: root.controller && root.controller.signInPending

        QQC2.Button {
            objectName: "browserSignInButton"
            text: qsTrId("home.common.browserSignIn")
            enabled: !parent.pending
            onClicked: root.controller ? root.controller.signInMicrosoft() : root.signInRequested()
        }
        QQC2.Button {
            objectName: "deviceSignInButton"
            text: qsTrId("home.common.deviceCodeSignIn")
            enabled: !parent.pending
            onClicked: root.controller ? root.controller.signInWithDeviceCode() : root.deviceCodeSignInRequested()
        }
        QQC2.Button {
            objectName: "cancelSignInButton"
            text: qsTrId("home.common.cancelSignIn")
            visible: parent.pending
            onClicked: root.controller.cancelSignIn()
        }
        QQC2.Button {
            objectName: "skipLoginButton"
            text: qsTrId("home.onboarding.login.later")
            enabled: !parent.pending
            onClicked: root.skipRequested()
        }
        Item { Layout.fillWidth: true }
    }

    // 设备码面板：与 HomePage.qml 一致，使用 AbstractCard + contentItem 让卡片高度随内容撑开。
    Kirigami.AbstractCard {
        id: deviceCard
        objectName: "deviceCard"
        visible: root.controller && root.controller.deviceCodeMode
        Layout.fillWidth: true

        contentItem: ColumnLayout {
            spacing: Kirigami.Units.smallSpacing

            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTrId("home.onboarding.login.deviceCode.prompt")
            }

            QQC2.Label {
                objectName: "deviceCode"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                font.family: "monospace"
                font.pixelSize: 28
                font.bold: true
                text: root.controller ? root.controller.deviceCode : ""
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                QQC2.Button {
                    objectName: "copyDeviceCode"
                    text: qsTrId("home.common.copyCode")
                    onClicked: root.controller.copyDeviceCode()
                }
                QQC2.Button {
                    objectName: "openDeviceUri"
                    text: qsTrId("home.common.openVerificationPage")
                    onClicked: root.controller.openDeviceVerificationUri()
                }
                Item { Layout.fillWidth: true }
                QQC2.Label {
                    objectName: "deviceCodeCountdown"
                    text: qsTrId("home.common.remainingSeconds").arg(root.remainingSeconds)
                    color: root.remainingSeconds <= 30 ? Kirigami.Theme.negativeTextColor
                                                       : Kirigami.Theme.textColor
                }
                QQC2.Button {
                    text: qsTrId("home.common.cancel")
                    onClicked: root.controller.cancelSignIn()
                }
            }
        }
    }

    Timer {
        id: countdownTimer
        interval: 1000
        repeat: true
        running: root.controller && root.controller.deviceCodeMode && root.remainingSeconds > 0
        onTriggered: {
            root.remainingSeconds = Math.max(0, root.remainingSeconds - 1)
            if (root.remainingSeconds === 0) {
                root.controller.expireDeviceCode()
            }
        }
    }

    function syncDeviceCode() {
        if (!root.controller || !root.controller.deviceCodeMode) return
        if (root.controller.deviceCode === root.trackedCode
            && root.controller.deviceCodeExpiresIn === root.trackedExpiresIn)
            return
        root.trackedCode = root.controller.deviceCode
        root.trackedExpiresIn = root.controller.deviceCodeExpiresIn
        root.remainingSeconds = root.controller.deviceCodeExpiresIn
    }

    Component.onCompleted: syncDeviceCode()

    Connections {
        target: root.controller
        function onChanged() { root.syncDeviceCode() }
    }
}
