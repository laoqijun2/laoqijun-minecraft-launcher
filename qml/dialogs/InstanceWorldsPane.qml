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
    property var noticeSpec: null
    property string noticeRaw: ""
    // 局部提示/错误与文件服务错误快照都依赖 localeRevision 重算；语言热切换只重渲染文本，
    // 不重读 saves/、不改世界列表或待删除项。
    readonly property string notice: {
        var lang = root.localeRevision
        return root.noticeRaw.length > 0 ? root.noticeRaw : (root.noticeSpec ? root.noticeSpec() : "")
    }
    property var errorSpec: null
    property string errorRaw: ""
    readonly property string errorText: {
        var lang = root.localeRevision
        if (root.fileErrorSnapshot) return root.renderFileErrorSnapshot(root.fileErrorSnapshot)
        return root.errorRaw.length > 0 ? root.errorRaw : (root.errorSpec ? root.errorSpec() : "")
    }

    function setNotice(spec, raw) { root.noticeSpec = spec || null; root.noticeRaw = raw || "" }
    function setError(spec, raw, snapshot) {
        root.errorSpec = spec || null
        root.errorRaw = raw || ""
        root.fileErrorSnapshot = snapshot || null
    }
    property string pendingPath: ""
    property string pendingName: ""

    function refresh() {
        root.setError(null)
        root.setNotice(null)
        if (!root.files || root.instanceId.length === 0) {
            root.worlds = []
            return
        }
        var list = root.files.worlds(root.instanceId)
        if (root.files.lastError) {
            root.worlds = []
            root.setFileError("")
            return
        }
        root.worlds = list || []
    }

    function openWorld(entry) {
        if (!root.files || !entry) return
        if (!root.files.openFolder(root.instanceId, entry.path))
            root.setFileError("")
    }

    function openSavesDirectory() {
        if (!root.files) return
        if (!root.files.openFolder(root.instanceId, "saves"))
            root.setFileError("")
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
        var failure = ok ? "" : root.fileErrorRaw()
        // 先捕获快照再 refresh，失败原因在刷新清除 InstanceFiles.error 后仍可按新语言重渲染。
        var snapshot = ok ? null : root.captureFileErrorSnapshot()
        root.pendingPath = ""
        root.pendingName = ""
        root.refresh()
        if (ok)
            root.setNotice(function() { return qsTrId("files.worlds.notice.removed").arg(name) })
        else
            root.setFileError(failure, snapshot)
    }

    function importWorldPath(path) {
        if (!root.files || root.gameRunning || !path || path.length === 0) return
        var ok = root.files.importFolder(root.instanceId, "saves", path)
        var failure = ok ? "" : root.fileErrorRaw()
        // 先捕获快照再 refresh，失败原因在刷新清除 InstanceFiles.error 后仍可按新语言重渲染。
        var snapshot = ok ? null : root.captureFileErrorSnapshot()
        root.refresh()
        if (ok)
            root.setNotice(function() { return qsTrId("files.worlds.notice.imported").arg(path) })
        else
            root.setFileError(failure, snapshot)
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
                text: qsTrId("files.worlds.heading")
            }
            QQC2.Button {
                objectName: "worldImportButton"
                text: qsTrId("files.worlds.import")
                icon.name: "folder-new"
                enabled: !root.gameRunning
                onClicked: folderPickerLoader.active = true
            }
            QQC2.Button {
                objectName: "worldOpenDirButton"
                text: qsTrId("files.worlds.openDir")
                icon.name: "folder-open"
                onClicked: root.openSavesDirectory()
            }
            QQC2.Button {
                objectName: "worldRefreshButton"
                text: qsTrId("files.common.refresh")
                icon.name: "view-refresh"
                onClicked: root.refresh()
            }
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            text: qsTrId("files.worlds.intro")
        }

        QQC2.Label {
            objectName: "worldRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: qsTrId("files.worlds.runningHint")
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
            text: qsTrId("files.worlds.empty")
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
                            textFormat: Text.PlainText
                            text: modelData.name
                            elide: Text.ElideMiddle
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            font: Kirigami.Theme.smallFont
                            color: modelData.hasLevel === true ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.negativeTextColor
                            elide: Text.ElideRight
                            text: {
                                var time = root.formatTime(modelData.modifiedMs) || qsTrId("files.worlds.meta.unknownTime")
                                return modelData.hasLevel === true ? time : qsTrId("files.worlds.meta.missingLevel").arg(time)
                            }
                        }
                    }
                    QQC2.Button {
                        objectName: "worldOpen-" + index
                        text: qsTrId("files.worlds.open")
                        icon.name: "folder-open"
                        onClicked: root.openWorld(modelData)
                    }
                    QQC2.Button {
                        objectName: "worldDelete-" + index
                        text: qsTrId("files.common.delete")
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
            textFormat: Text.PlainText
            text: root.errorText.length > 0 ? root.errorText : root.notice
        }
    }

    Loader {
        id: folderPickerLoader
        objectName: "worldFolderPickerLoader"
        active: false
        source: "../FolderPicker.qml"
        onLoaded: {
            item.title = Qt.binding(function() { return qsTrId("files.worlds.picker.title") })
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
        title: qsTrId("files.worlds.remove.title")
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
                textFormat: Text.PlainText
                text: qsTrId("files.worlds.remove.confirmTitle").arg(root.pendingName)
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.negativeTextColor
                textFormat: Text.PlainText
                text: qsTrId("files.worlds.remove.body").arg(root.pendingName)
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "worldRemoveCancelButton"
                    text: qsTrId("files.common.cancel")
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "worldRemoveConfirmButton"
                    text: qsTrId("files.worlds.remove.confirm")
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