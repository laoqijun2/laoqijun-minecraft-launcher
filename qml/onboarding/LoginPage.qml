import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: "微软账号"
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
        text: "登录微软账号"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "登录微软账号以确认 Minecraft 游戏资格并保存在线身份。"
              + "可选择「浏览器登录」（授权码 + PKCE，经本机环回回调）或「设备码登录」"
              + "（在微软官方页面输入一次性代码）；两者都在微软官方页面输入账号，"
              + "启动器不读取也不保存 Microsoft 账号密码。"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: root.controller && root.controller.loggedIn
              ? "当前状态：已登录微软账号。"
              : "当前状态：尚未登录；也可以稍后在设置中登录，或使用自定义离线账号。"
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.smallSpacing
        property bool pending: root.controller && root.controller.signInPending

        QQC2.Button {
            objectName: "browserSignInButton"
            text: "浏览器登录"
            enabled: !parent.pending
            onClicked: root.controller ? root.controller.signInMicrosoft() : root.signInRequested()
        }
        QQC2.Button {
            objectName: "deviceSignInButton"
            text: "设备码登录"
            enabled: !parent.pending
            onClicked: root.controller ? root.controller.signInWithDeviceCode() : root.deviceCodeSignInRequested()
        }
        QQC2.Button {
            objectName: "cancelSignInButton"
            text: "取消登录"
            visible: parent.pending
            onClicked: root.controller.cancelSignIn()
        }
        QQC2.Button {
            objectName: "skipLoginButton"
            text: "稍后再说"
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
                text: "请在系统浏览器打开验证页面并输入下方一次性代码："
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
                    text: "复制代码"
                    onClicked: root.controller.copyDeviceCode()
                }
                QQC2.Button {
                    objectName: "openDeviceUri"
                    text: "打开验证页面"
                    onClicked: root.controller.openDeviceVerificationUri()
                }
                Item { Layout.fillWidth: true }
                QQC2.Label {
                    objectName: "deviceCodeCountdown"
                    text: "剩余 " + root.remainingSeconds + " 秒"
                    color: root.remainingSeconds <= 30 ? Kirigami.Theme.negativeTextColor
                                                       : Kirigami.Theme.textColor
                }
                QQC2.Button {
                    text: "取消"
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
                root.controller.cancelSignIn("设备码已过期，请重新点击「设备码登录」获取新代码。")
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
