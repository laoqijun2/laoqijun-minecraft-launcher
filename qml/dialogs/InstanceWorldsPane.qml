// 世界（存档）分区：列出实例 saves/ 下的真实世界文件夹，显示世界图标与最后修改时间；
// 支持导入世界文件夹、打开存档目录、打开单个世界与删除（二次确认）。
// 游戏运行中禁用导入/删除，避免与游戏自动保存冲突。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-worlds"

    property var worlds: []
    property string notice: ""
    property string errorText: ""
    property string pendingPath: ""
    property string pendingName: ""

    function refresh() {
        root.errorText = ""
        root.notice = ""
        if (!root.files || root.instanceId.length === 0) {
            root.worlds = []
            return
        }
        var list = root.files.worlds(root.instanceId)
        if (root.files.lastError) {
            root.worlds = []
            root.errorText = String(root.files.lastError)
            return
        }
        root.worlds = list || []
    }

    function openWorld(entry) {
        if (!root.files || !entry) return
        if (!root.files.openFolder(root.instanceId, entry.path))
            root.errorText = root.fileError()
    }

    function openSavesDirectory() {
        if (!root.files) return
        if (!root.files.openFolder(root.instanceId, "saves"))
            root.errorText = root.fileError()
    }

    function askRemove(entry) {
        if (!entry || root.gameRunning) return
        root.pendingPath = entry.path
        root.pendingName = entry.name
        removeDialog.open()
    }

    function confirmRemove() {
        if (!root.files || root.pendingPath.length === 0) return
        var name = root.pendingName
        var ok = root.files.removeEntry(root.instanceId, root.pendingPath)
        var failure = ok ? "" : root.fileError()
        root.pendingPath = ""
        root.pendingName = ""
        root.refresh()
        if (ok)
            root.notice = "已删除世界 " + name
        else
            root.errorText = failure.length > 0 ? failure : "删除世界失败"
    }

    function importWorldPath(path) {
        if (!root.files || root.gameRunning || !path || path.length === 0) return
        var ok = root.files.importFolder(root.instanceId, "saves", path)
        var failure = ok ? "" : root.fileError()
        root.refresh()
        if (ok)
            root.notice = "已导入世界文件夹 " + path
        else
            root.errorText = failure.length > 0 ? failure : "导入世界失败"
    }

    onInstanceIdChanged: root.refresh()
    onGameRunningChanged: root.refresh()
    Component.onCompleted: root.refresh()

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.smallSpacing

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 2
                text: "世界（saves/）"
            }
            QQC2.Button {
                objectName: "worldImportButton"
                text: "导入世界…"
                icon.name: "folder-new"
                enabled: !root.gameRunning
                onClicked: folderPickerLoader.active = true
            }
            QQC2.Button {
                objectName: "worldOpenDirButton"
                text: "打开存档目录"
                icon.name: "folder-open"
                onClicked: root.openSavesDirectory()
            }
            QQC2.Button {
                objectName: "worldRefreshButton"
                text: "刷新"
                icon.name: "view-refresh"
                onClicked: root.refresh()
            }
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            text: "存档位于本实例自己的 saves/ 目录，与其他实例互不影响。删除世界会永久删除 saves/ 里的对应文件夹，无法恢复；导入会把所选世界文件夹复制进来（不会移动原文件）。"
        }

        QQC2.Label {
            objectName: "worldRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: "游戏运行中：结束进程后才能导入或删除世界，避免与游戏自动保存冲突。"
        }

        QQC2.Label {
            objectName: "worldEmptyLabel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            visible: root.worlds.length === 0
            text: "还没有世界。进入游戏新建世界后，存档会出现在这里；也可以点击「导入世界…」复制一个已有的世界文件夹。"
        }

        ListView {
            id: worldList
            objectName: "worldList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.worlds.length > 0
            model: root.worlds
            delegate: Rectangle {
                width: ListView.view ? ListView.view.width : 0
                implicitHeight: worldRow.implicitHeight + Kirigami.Units.smallSpacing * 2
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.backgroundColor

                RowLayout {
                    id: worldRow
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Kirigami.Units.smallSpacing
                    anchors.rightMargin: Kirigami.Units.smallSpacing
                    spacing: Kirigami.Units.smallSpacing

                    Image {
                        objectName: "worldIcon-" + index
                        visible: modelData.iconUrl !== undefined && modelData.iconUrl !== null && String(modelData.iconUrl).length > 0
                        source: visible ? String(modelData.iconUrl) : ""
                        sourceSize: Qt.size(48, 48)
                        fillMode: Image.PreserveAspectCrop
                        asynchronous: true
                        cache: false
                        Layout.preferredWidth: 48
                        Layout.preferredHeight: 48
                    }
                    Kirigami.Icon {
                        visible: !(modelData.iconUrl !== undefined && modelData.iconUrl !== null && String(modelData.iconUrl).length > 0)
                        source: "folder"
                        implicitWidth: 48
                        implicitHeight: 48
                        color: Kirigami.Theme.textColor
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        QQC2.Label {
                            Layout.fillWidth: true
                            text: modelData.name
                            elide: Text.ElideMiddle
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            font: Kirigami.Theme.smallFont
                            color: modelData.hasLevel === true ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.negativeTextColor
                            elide: Text.ElideRight
                            text: (root.formatTime(modelData.modifiedMs) || "未知时间")
                                  + (modelData.hasLevel === true ? "" : " · 缺少 level.dat，游戏可能无法载入")
                        }
                    }
                    QQC2.Button {
                        objectName: "worldOpen-" + index
                        text: "打开"
                        icon.name: "folder-open"
                        onClicked: root.openWorld(modelData)
                    }
                    QQC2.Button {
                        objectName: "worldDelete-" + index
                        text: "删除"
                        enabled: !root.gameRunning
                        onClicked: root.askRemove(modelData)
                    }
                }
            }
        }

        QQC2.Label {
            objectName: "worldStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WrapAnywhere
            font: Kirigami.Theme.smallFont
            color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            visible: root.errorText.length > 0 || root.notice.length > 0
            text: root.errorText.length > 0 ? root.errorText : root.notice
        }
    }

    Loader {
        id: folderPickerLoader
        objectName: "worldFolderPickerLoader"
        active: false
        source: "../FolderPicker.qml"
        onLoaded: {
            item.title = "选择世界文件夹（包含 level.dat）"
            item.initialPath = ""
            item.directoryChosen.connect(function(path) { root.importWorldPath(path) })
            item.open()
        }
        Connections {
            target: folderPickerLoader.item
            enabled: folderPickerLoader.item !== null
            function onClosed() { folderPickerLoader.active = false }
        }
    }

    QQC2.Dialog {
        id: removeDialog
        objectName: "worldRemoveDialog"
        title: "删除世界"
        modal: true
        anchors.centerIn: QQC2.Overlay.overlay
        closePolicy: QQC2.Popup.CloseOnEscape
        width: Math.min(Kirigami.Units.gridUnit * 26, parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 26)
        padding: Kirigami.Units.largeSpacing
        contentItem: ColumnLayout {
            spacing: Kirigami.Units.largeSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 3
                text: "确定删除世界「" + root.pendingName + "」？"
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.negativeTextColor
                text: "存档文件夹 saves/" + root.pendingName + " 会被永久删除，无法恢复；共享的游戏版本和其他实例不受影响。此操作不可撤销。"
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "worldRemoveCancelButton"
                    text: "取消"
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "worldRemoveConfirmButton"
                    text: "删除世界"
                    highlighted: true
                    onClicked: {
                        removeDialog.close()
                        root.confirmRemove()
                    }
                }
            }
        }
    }
}
