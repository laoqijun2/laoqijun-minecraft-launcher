import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: "微软账号"
    signal signInRequested()
    signal skipRequested()
    spacing: Kirigami.Units.largeSpacing
    signal configureJavaRequested()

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
              + "登录会在系统浏览器中完成，由本机提供的微软应用接入配置发起；"
              + "如果没有配置，登录入口不会发出任何请求。"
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

        QQC2.Button {
            text: "登录微软账号"
            onClicked: root.signInRequested()
        }
        QQC2.Button {
            text: "稍后再说"
            onClicked: root.skipRequested()
        }
        Item { Layout.fillWidth: true }
    }
}
