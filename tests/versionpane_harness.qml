// 版本分区离线验证用外壳：按真实 InstanceWindow 的 740×580 最小尺寸布局复刻
// （边距 largeSpacing、头部约 48、左侧 11 栏导航 gridUnit*11、右侧分区内容、底部按钮行），
// 右侧只放 InstanceVersionPane。测试经对象名找不到的依赖都由上下文属性注入。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../qml/dialogs" as Dialogs

QQC2.ApplicationWindow {
    id: harness
    objectName: "versionHarnessWindow"
    width: 740
    height: 580
    visible: false
    color: Kirigami.Theme.backgroundColor
    property int exportCount: 0
    property string instanceId: "inst-a"
    // 控制版本分区是否加载：false 时 Loader 销毁分区，模拟切换栏/关闭窗口前的卸载。
    property bool paneLoaded: true
    property string detailName: "Alpha"
    property string detailGame: "1.20.1"
    property string detailLoader: "Fabric 0.15.11"
    readonly property var sections: ["Minecraft 日志", "版本", "Mod", "资源包", "光影包", "备注", "世界", "服务器", "截图", "设置", "其他日志"]

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // 头部（与 InstanceWindow 同等高度量级）。
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.largeSpacing
            Kirigami.Icon {
                source: "package-x-generic"
                implicitWidth: Kirigami.Units.iconSizes.large
                implicitHeight: Kirigami.Units.iconSizes.large
                color: Kirigami.Theme.textColor
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Kirigami.Heading { level: 1; text: harness.detailName; elide: Text.ElideRight; Layout.fillWidth: true }
                QQC2.Label { text: harness.detailGame + " · " + harness.detailLoader; color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight; Layout.fillWidth: true }
            }
            QQC2.Label { text: "未运行"; color: Kirigami.Theme.neutralTextColor }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Kirigami.Units.largeSpacing

            Rectangle {
                Layout.preferredWidth: Kirigami.Units.gridUnit * 11
                Layout.fillHeight: true
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.backgroundColor
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.smallSpacing
                    spacing: 2
                    Repeater {
                        model: harness.sections
                        delegate: Rectangle {
                            id: navRow
                            required property var modelData
                            Layout.fillWidth: true
                            Layout.preferredHeight: Kirigami.Units.gridUnit * 2.0
                            radius: Kirigami.Units.cornerRadius
                            readonly property bool selected: navRow.modelData === "版本"
                            color: selected ? Kirigami.Theme.highlightColor : "transparent"
                            QQC2.Label {
                                anchors.left: parent.left
                                anchors.leftMargin: Kirigami.Units.smallSpacing * 1.5
                                anchors.verticalCenter: parent.verticalCenter
                                text: navRow.modelData
                                color: navRow.selected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                            }
                        }
                    }
                    Item { Layout.fillHeight: true }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: Kirigami.Units.smallSpacing
                // 与真实 InstanceWindow 的 Loader 对齐：paneLoaded=false 时销毁版本分区。
                Loader {
                    id: versionPaneLoader
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    active: harness.paneLoaded
                    sourceComponent: Dialogs.InstanceVersionPane {
                        instanceId: harness.instanceId
                        exportHandler: function() { harness.exportCount += 1 }
                    }
                }
            }
        }

        // 底部按钮行（启动 / 结束 / 关闭）。
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Button { text: "启动游戏" }
            QQC2.Button { text: "结束进程"; enabled: false }
            Item { Layout.fillWidth: true }
            QQC2.Button { text: "关闭" }
        }
    }
}
