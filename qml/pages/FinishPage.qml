import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: "完成"
    signal configureJavaRequested()
    spacing: Kirigami.Units.largeSpacing
    signal skipRequested()
    signal signInRequested()

    function summaryText() {
        if (!root.controller)
            return "尚未连接引导控制器。"
        var appearanceNames = { system: "跟随系统", dark: "始终深色", light: "始终浅色" }
        var sourceNames = ["自动（BMCLAPI 优先）", "仅官方源", "仅 BMCLAPI"]
        var proxyNames = ["跟随系统", "直连", "HTTP 代理", "SOCKS5 代理"]
        var appearance = appearanceNames[root.controller.appearance] || "跟随系统"
        var source = sourceNames[root.controller.downloadSourceMode] || "自动"
        var proxy = proxyNames[root.controller.proxyMode] || "跟随系统"
        var java = root.controller.javaPath || "尚未指定（按自动检测 / 自动下载处理）"
        var login = root.controller.loggedIn ? "已登录" : "未登录（可稍后登录）"
        return "Java 运行时：" + java + "\n"
             + "内存分配：" + root.controller.minMemoryMb + " – " + root.controller.maxMemoryMb + " MB\n"
             + "外观：" + appearance + "\n"
             + "下载源：" + source + "\n"
             + "代理：" + proxy + "\n"
             + "微软账号：" + login
    }

    property string summary: root.summaryText()

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: "完成设置"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "请确认以下选择；点击「完成」后写入 setup.json 并进入主界面。"
    }

    Rectangle {
        Layout.fillWidth: true
        radius: Kirigami.Units.smallSpacing
        color: Kirigami.Theme.alternateBackgroundColor
        border.color: Kirigami.Theme.highlightColor
        border.width: 1

        QQC2.Label {
            anchors.margins: Kirigami.Units.largeSpacing
            anchors.fill: parent
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.textColor
            text: root.summary
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.smallSpacing

        QQC2.Button {
            text: "重新配置 Java"
            onClicked: root.configureJavaRequested()
        }
        Item { Layout.fillWidth: true }
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "完成状态会保存在应用数据目录的 setup.json；"
              + "以后可在设置中重新打开首次运行引导，按需调整这些选项。"
    }

    Connections {
        target: root.controller
        function onChanged() { root.summary = root.summaryText() }
    }
}
