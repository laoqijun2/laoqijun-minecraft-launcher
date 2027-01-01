// 实例文件管理分区（Mod / 资源包 / 光影包共用）：列出实例目录里的真实文件，
// 支持添加本地文件、导入文件夹（资源包/光影包）、启用/禁用（重命名为 .disabled / 复原）、
// 打开所在目录、删除（二次确认）。游戏运行中禁用修改类操作，避免与游戏读写冲突。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

InstancePane {
    id: root
    objectName: "instancePane-" + root.folder

    // mods / resourcepacks / shaderpacks；由 InstanceWindow 在加载分区时设置。
    property string folder: "mods"
    property var entries: []
    property var noticeSpec: null
    property string noticeRaw: ""
    // 局部提示/错误与文件服务错误快照都依赖 localeRevision 重算；语言热切换只重渲染文本，
    // 不重跑操作、不触发文件 I/O，也不改列表/选中项/原始数据。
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
    property string pendingLabel: ""

    readonly property bool isMods: root.folder === "mods"
    readonly property bool isResource: root.folder === "resourcepacks"
    readonly property bool isShader: root.folder === "shaderpacks"
    readonly property string sectionTitle: root.isMods ? qsTrId("files.files.section.mod") : (root.isResource ? qsTrId("files.files.section.resource") : qsTrId("files.files.section.shader"))
    readonly property string folderLabel: root.isMods ? "mods" : (root.isResource ? "resourcepacks" : "shaderpacks")
    readonly property string addTitle: root.isMods ? qsTrId("files.files.addTitle.mod") : (root.isResource ? qsTrId("files.files.addTitle.resource") : qsTrId("files.files.addTitle.shader"))
    readonly property string importTitle: root.isMods ? "" : (root.isResource ? qsTrId("files.files.importTitle.resource") : qsTrId("files.files.importTitle.shader"))
    readonly property var addFilters: root.isMods
                                         ? [qsTrId("files.files.filter.mod"), qsTrId("files.files.filter.all")]
                                         : (root.isResource ? [qsTrId("files.files.filter.resource"), qsTrId("files.files.filter.all")] : [qsTrId("files.files.filter.shader"), qsTrId("files.files.filter.all")])
    readonly property string emptyHint: root.isMods
                                        ? qsTrId("files.files.empty.mod")
                                        : (root.isResource
                                           ? qsTrId("files.files.empty.resource")
                                           : qsTrId("files.files.empty.shader"))

    function refresh() {
        root.setError(null)
        root.setNotice(null)
        if (!root.files || root.instanceId.length === 0) {
            root.entries = []
            return
        }
        var list = root.files.entries(root.instanceId, root.folder)
        if (root.files.lastError) {
            root.entries = []
            root.setFileError("")
            return
        }
        root.entries = list || []
    }

    function toggle(entry) {
        if (!root.files || root.gameRunning || !entry) return
        var wasEnabled = entry.enabled === true
        if (root.files.setEnabled(root.instanceId, root.folder, entry.path, !entry.enabled)) {
            root.refresh()
            root.setNotice(function() {
                return qsTrId(wasEnabled ? "files.files.notice.disabled" : "files.files.notice.enabled").arg(entry.displayName)
            })
        } else {
            root.setFileError("")
            root.setNotice(null)
        }
    }

    function addPaths(urls) {
        if (!root.files || root.gameRunning || !urls || urls.length === 0) return
        var ok = root.files.addFiles(root.instanceId, root.folder, urls)
        var failure = ok ? "" : root.fileErrorRaw()
        // refresh() 会清除 InstanceFiles.error：先捕获稳定快照，刷新后再展示所属操作的失败原因。
        var snapshot = ok ? null : root.captureFileErrorSnapshot()
        var addedCount = urls.length
        root.refresh()
        if (ok) {
            root.setNotice(function() { return qsTrId("files.files.notice.added").arg(addedCount) })
        } else {
            root.setFileError(failure, snapshot)
        }
    }

    function importFolderPath(path) {
        if (!root.files || root.gameRunning || !path || path.length === 0) return
        var ok = root.files.importFolder(root.instanceId, root.folder, path)
        var failure = ok ? "" : root.fileErrorRaw()
        // 先捕获快照再 refresh，失败原因在刷新清除 InstanceFiles.error 后仍可按新语言重渲染。
        var snapshot = ok ? null : root.captureFileErrorSnapshot()
        root.refresh()
        if (ok) {
            root.setNotice(function() { return qsTrId("files.files.notice.imported").arg(path) })
        } else {
            root.setFileError(failure, snapshot)
        }
    }

    function openLocation(path) {
        if (!root.files) return
        var ok = path.length > 0 ? root.files.openFolder(root.instanceId, path)
                                 : root.files.openFolder(root.instanceId, root.folder)
        if (!ok) root.setFileError("")
    }

    function askRemove(entry) {
        if (!entry || root.gameRunning) return
        root.pendingPath = entry.path
        root.pendingLabel = entry.displayName
        removeDialog.open()
    }

    function confirmRemove() {
        if (!root.files || root.pendingPath.length === 0) return
        var label = root.pendingLabel
        var ok = root.files.removeEntry(root.instanceId, root.pendingPath)
        var failure = ok ? "" : root.fileErrorRaw()
        // 先捕获快照再 refresh/清空待删除状态，失败原因在刷新清除错误后仍可重渲染。
        var snapshot = ok ? null : root.captureFileErrorSnapshot()
        root.pendingPath = ""
        root.pendingLabel = ""
        root.refresh()
        if (ok) {
            root.setNotice(function() { return qsTrId("files.files.notice.removed").arg(label) })
        } else {
            root.setFileError(failure, snapshot)
        }
    }

    onInstanceIdChanged: root.refresh()
    onFolderChanged: root.refresh()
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
                text: Format.formatArgs(qsTrId("files.files.heading"), [root.sectionTitle, root.folderLabel])
                elide: Text.ElideRight
            }
            QQC2.Button {
                objectName: "fileAddButton"
                text: root.isMods ? qsTrId("files.files.add.mod") : (root.isResource ? qsTrId("files.files.add.resource") : qsTrId("files.files.add.shader"))
                icon.name: "list-add"
                enabled: !root.gameRunning
                onClicked: addDialog.open()
            }
            QQC2.Button {
                objectName: "fileFolderImportButton"
                visible: !root.isMods
                text: qsTrId("files.files.importFolder")
                icon.name: "folder-new"
                enabled: !root.gameRunning
                onClicked: folderPickerLoader.active = true
            }
            QQC2.Button {
                objectName: "fileOpenDirButton"
                text: qsTrId("files.files.openDir")
                icon.name: "folder-open"
                onClicked: root.openLocation("")
            }
            QQC2.Button {
                objectName: "fileRefreshButton"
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
            text: root.isMods
                  ? qsTrId("files.files.intro.mod")
                  : (root.isResource
                     ? qsTrId("files.files.intro.resource")
                     : qsTrId("files.files.intro.shader"))
        }

        QQC2.Label {
            objectName: "fileRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: qsTrId("files.files.runningHint")
        }

        QQC2.Label {
            objectName: "fileEmptyLabel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            visible: root.entries.length === 0
            text: root.emptyHint
        }

        ListView {
            id: fileList
            objectName: "fileList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.entries.length > 0
            model: root.entries
            delegate: Rectangle {
                id: entryRow
                width: ListView.view ? ListView.view.width : 0
                implicitHeight: rowLayout.implicitHeight + Kirigami.Units.smallSpacing * 2
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.backgroundColor

                RowLayout {
                    id: rowLayout
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Kirigami.Units.smallSpacing
                    anchors.rightMargin: Kirigami.Units.smallSpacing
                    spacing: Kirigami.Units.smallSpacing

                    Kirigami.Icon {
                        source: modelData.isDir ? "folder" : "application-x-addon"
                        implicitWidth: Kirigami.Units.iconSizes.smallMedium
                        implicitHeight: Kirigami.Units.iconSizes.smallMedium
                        color: Kirigami.Theme.textColor
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        QQC2.Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: modelData.displayName
                            elide: Text.ElideMiddle
                            color: modelData.enabled ? Kirigami.Theme.textColor : Kirigami.Theme.disabledTextColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            font: Kirigami.Theme.smallFont
                            color: Kirigami.Theme.neutralTextColor
                            elide: Text.ElideRight
                            textFormat: Text.PlainText
                            text: Format.formatArgs(qsTrId("files.files.meta"), [modelData.displayName, modelData.isDir ? qsTrId("files.files.meta.folder") : root.formatSize(modelData.size)])
                        }
                    }
                    QQC2.Label {
                        text: modelData.enabled ? qsTrId("files.files.status.enabled") : qsTrId("files.files.status.disabled")
                        font: Kirigami.Theme.smallFont
                        color: modelData.enabled ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor
                    }
                    QQC2.Button {
                        objectName: "fileToggle-" + index
                        text: modelData.enabled ? qsTrId("files.files.toggle.disable") : qsTrId("files.files.toggle.enable")
                        enabled: !root.gameRunning
                        onClicked: root.toggle(modelData)
                    }
                    QQC2.Button {
                        objectName: "fileOpen-" + index
                        text: qsTrId("files.files.openLocation")
                        onClicked: root.openLocation(modelData.isDir ? modelData.path : root.folder)
                    }
                    QQC2.Button {
                        objectName: "fileDelete-" + index
                        text: qsTrId("files.common.delete")
                        enabled: !root.gameRunning
                        onClicked: root.askRemove(modelData)
                    }
                }
            }
        }

        QQC2.Label {
            objectName: "fileStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WrapAnywhere
            font: Kirigami.Theme.smallFont
            color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            visible: root.errorText.length > 0 || root.notice.length > 0
            textFormat: Text.PlainText
            text: root.errorText.length > 0 ? root.errorText : root.notice
        }
    }

    FileDialog {
        id: addDialog
        title: root.addTitle
        fileMode: FileDialog.OpenFiles
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: root.addFilters
        onAccepted: root.addPaths(selectedFiles)
    }

    Loader {
        id: folderPickerLoader
        objectName: "fileFolderPickerLoader"
        active: false
        source: "../FolderPicker.qml"
        onLoaded: {
            item.title = Qt.binding(function() { return root.importTitle })
            item.initialPath = ""
            item.directoryChosen.connect(function(path) { root.importFolderPath(path) })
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
        objectName: "fileRemoveDialog"
        title: qsTrId("files.files.remove.title").arg(root.sectionTitle)
        modal: true
        anchors.centerIn: QQC2.Overlay.overlay
        closePolicy: QQC2.Popup.CloseOnEscape
        width: Math.min(Kirigami.Units.gridUnit * 24, parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 24)
        padding: Kirigami.Units.largeSpacing
        contentItem: ColumnLayout {
            spacing: Kirigami.Units.largeSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 3
                textFormat: Text.PlainText
                text: qsTrId("files.files.remove.confirmTitle").arg(root.pendingLabel)
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: root.isMods
                      ? qsTrId("files.files.remove.body.mod")
                      : (root.isResource ? qsTrId("files.files.remove.body.resource")
                                           : qsTrId("files.files.remove.body.shader"))
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "fileRemoveCancelButton"
                    text: qsTrId("files.common.cancel")
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "fileRemoveConfirmButton"
                    text: qsTrId("files.common.delete")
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