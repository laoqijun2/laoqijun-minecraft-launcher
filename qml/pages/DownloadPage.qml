import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: "下载源与代理"
    spacing: Kirigami.Units.largeSpacing
    signal skipRequested()
    signal signInRequested()
    signal configureJavaRequested()

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: "下载源与代理"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "自动模式优先使用 BMCLAPI 镜像，失败时按文件回退官方源；"
              + "锁定下载源后不会在未经许可的情况下改用其他来源。"
    }

    QQC2.ButtonGroup {
        id: sourceGroup
        buttons: [autoSource, officialSource, bmclSource]
    }

    QQC2.RadioButton {
        id: autoSource
        Layout.fillWidth: true
        text: "自动（BMCLAPI 优先，失败按文件换源）"
        checked: !root.controller || root.controller.downloadSourceMode === 0
        onToggled: {
            if (checked && root.controller)
                root.controller.downloadSourceMode = 0
        }
    }
    QQC2.RadioButton {
        id: officialSource
        Layout.fillWidth: true
        text: "仅官方源（锁定下载源）"
        checked: root.controller && root.controller.downloadSourceMode === 1
        onToggled: {
            if (checked && root.controller)
                root.controller.downloadSourceMode = 1
        }
    }
    QQC2.RadioButton {
        id: bmclSource
        Layout.fillWidth: true
        text: "仅 BMCLAPI（锁定下载源）"
        checked: root.controller && root.controller.downloadSourceMode === 2
        onToggled: {
            if (checked && root.controller)
                root.controller.downloadSourceMode = 2
        }
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 3
        text: "代理"
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.largeSpacing

        QQC2.Label { text: "代理模式" }
        QQC2.ComboBox {
            id: proxyCombo
            Layout.preferredWidth: Kirigami.Units.gridUnit * 18
            model: ["跟随系统", "直连", "HTTP 代理", "SOCKS5 代理"]
            currentIndex: root.controller ? root.controller.proxyMode : 0
            onActivated: {
                if (root.controller)
                    root.controller.proxyMode = currentIndex
            }
        }
        Item { Layout.fillWidth: true }
    }

    Connections {
        target: root.controller
        function onChanged() {
            if (!root.controller)
                return
            autoSource.checked = root.controller.downloadSourceMode === 0
            officialSource.checked = root.controller.downloadSourceMode === 1
            bmclSource.checked = root.controller.downloadSourceMode === 2
            proxyCombo.currentIndex = root.controller.proxyMode
        }
    }
}
