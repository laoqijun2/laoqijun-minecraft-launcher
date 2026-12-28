// 版本分区：显示固定实例的版本/加载器/共享版本目录/实例目录等真实信息；
// 提供打开版本目录、打开实例目录与导出 LQJ 整合包入口（导出窗口由 InstanceWindow 按需创建）。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-version"

    // 由 InstanceWindow 注入：按需创建 PackExportWindow 的回调。
    property var exportHandler: null
    property var details: ({})
    property string errorText: ""
    property string notice: ""

    readonly property string name: root.details && root.details.name ? String(root.details.name) : ""
    readonly property string groupName: root.details && root.details.group ? String(root.details.group) : ""
    readonly property string iconName: root.details && root.details.icon ? String(root.details.icon) : ""
    readonly property string gameVersion: root.details && root.details.gameVersion ? String(root.details.gameVersion) : ""
    readonly property string loaderText: root.details && root.details.loaderText ? String(root.details.loaderText) : ""
    readonly property string versionDirectory: root.details && root.details.versionDirectory ? String(root.details.versionDirectory) : ""
    readonly property string directory: root.details && root.details.directory ? String(root.details.directory) : ""
    readonly property string javaText: root.details && root.details.javaText ? String(root.details.javaText) : ""
    readonly property string javaChoice: root.details && root.details.javaChoice ? String(root.details.javaChoice) : ""

    function sync() {
        root.errorText = ""
        root.notice = ""
        if (!root.controller || typeof root.controller.instanceDetails !== "function" || root.instanceId.length === 0) {
            root.details = ({})
            return
        }
        var data = root.controller.instanceDetails(root.instanceId)
        root.details = (data && data.id !== undefined) ? data : ({})
    }

    function openVersionDirectory() {
        if (!root.files) return
        if (!root.files.openVersionFolder(root.instanceId))
            root.errorText = root.fileError()
    }

    function openInstanceDirectory() {
        if (!root.files) return
        if (!root.files.openFolder(root.instanceId, ""))
            root.errorText = root.fileError()
    }

    function requestExport() {
        if (typeof root.exportHandler === "function")
            root.exportHandler()
    }

    onInstanceIdChanged: root.sync()
    Component.onCompleted: root.sync()

    Connections {
        target: root.controller
        function onInstancesChanged() { root.sync() }
    }

    QQC2.ScrollView {
        id: scroll
        anchors.fill: parent
        clip: true
        contentWidth: availableWidth

        ColumnLayout {
            width: scroll.availableWidth
            spacing: Kirigami.Units.largeSpacing

            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    Layout.fillWidth: true
                    level: 2
                    text: "版本信息"
                }
                QQC2.Button {
                    objectName: "instanceVersionRefreshButton"
                    text: "刷新"
                    icon.name: "view-refresh"
                    onClicked: root.sync()
                }
            }

            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font: Kirigami.Theme.smallFont
                color: Kirigami.Theme.neutralTextColor
                text: "共享的游戏版本目录只读复用；存档、模组、资源包、光影包与配置都保存在本实例自己的目录里。"
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: Kirigami.Units.largeSpacing
                rowSpacing: Kirigami.Units.smallSpacing

                QQC2.Label { text: "实例名称"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    objectName: "versionNameValue"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.name.length > 0 ? root.name : "—"
                }
                QQC2.Label { text: "分组"; color: Kirigami.Theme.neutralTextColor; visible: root.groupName.length > 0 }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    visible: root.groupName.length > 0
                    text: root.groupName
                }
                QQC2.Label { text: "游戏版本"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    objectName: "versionGameValue"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.gameVersion.length > 0 ? root.gameVersion : "—"
                }
                QQC2.Label { text: "模组加载器"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    objectName: "versionLoaderValue"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.loaderText.length > 0 ? root.loaderText : "原版（无加载器）"
                }
                QQC2.Label { text: "图标标识"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.iconName.length > 0 ? root.iconName : "默认图标"
                }
                QQC2.Label { text: "Java 运行时"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    objectName: "versionJavaValue"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.javaText.length > 0 ? root.javaText : "跟随启动检查结果"
                }
                QQC2.Label { text: "版本目录（共享只读）"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    objectName: "versionDirectoryValue"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.versionDirectory.length > 0 ? root.versionDirectory : "—"
                }
                QQC2.Label { text: "实例目录"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    objectName: "versionInstanceDirectoryValue"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.directory.length > 0 ? root.directory : "—"
                }
                QQC2.Label { text: "实例 ID"; color: Kirigami.Theme.neutralTextColor }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: root.instanceId
                }
            }

            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font: Kirigami.Theme.smallFont
                color: Kirigami.Theme.neutralTextColor
                text: "更改游戏版本或模组加载器需要新建或重新安装实例；删除本实例不会删除共享的游戏版本目录。"
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                QQC2.Button {
                    objectName: "instanceOpenVersionDirButton"
                    text: "打开版本目录"
                    icon.name: "folder-open"
                    enabled: root.versionDirectory.length > 0
                    onClicked: root.openVersionDirectory()
                }
                QQC2.Button {
                    objectName: "instanceOpenInstanceDirButton"
                    text: "打开实例目录"
                    icon.name: "folder-open"
                    enabled: root.directory.length > 0
                    onClicked: root.openInstanceDirectory()
                }
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "instanceVersionExportButton"
                    text: "导出 LQJ 整合包…"
                    icon.name: "archive-insert"
                    highlighted: true
                    onClicked: root.requestExport()
                }
            }

            QQC2.Label {
                objectName: "versionStatusLabel"
                Layout.fillWidth: true
                wrapMode: Text.WrapAnywhere
                font: Kirigami.Theme.smallFont
                color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                visible: root.errorText.length > 0 || root.notice.length > 0
                text: root.errorText.length > 0 ? root.errorText : root.notice
            }
        }
    }
}
