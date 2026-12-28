// 实例文件管理分区（Mod / 资源包 / 光影包共用）：列出实例目录里的真实文件，
// 支持添加本地文件、导入文件夹（资源包/光影包）、启用/禁用（重命名为 .disabled / 复原）、
// 打开所在目录、删除（二次确认）。游戏运行中禁用修改类操作，避免与游戏读写冲突。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-" + root.folder

    // mods / resourcepacks / shaderpacks；由 InstanceWindow 在加载分区时设置。
    property string folder: "mods"
    property var entries: []
    property string notice: ""
    property string errorText: ""
    property string pendingPath: ""
    property string pendingLabel: ""

    readonly property bool isMods: root.folder === "mods"
    readonly property bool isResource: root.folder === "resourcepacks"
    readonly property bool isShader: root.folder === "shaderpacks"
    readonly property string sectionTitle: root.isMods ? "Mod" : (root.isResource ? "资源包" : "光影包")
    readonly property string folderLabel: root.isMods ? "mods" : (root.isResource ? "resourcepacks" : "shaderpacks")
    readonly property string addTitle: root.isMods ? "添加 Mod 文件" : (root.isResource ? "添加资源包文件" : "添加光影包文件")
    readonly property string importTitle: root.isMods ? "" : (root.isResource ? "导入资源包文件夹" : "导入光影包文件夹")
    readonly property var addFilters: root.isMods
                                         ? ["Mod 文件 (*.jar *.zip)", "所有文件 (*)"]
                                         : (root.isResource ? ["资源包 (*.zip)", "所有文件 (*)"] : ["光影包 (*.zip)", "所有文件 (*)"])
    readonly property string emptyHint: root.isMods
                                        ? "还没有 Mod。点击「添加 Mod…」选择本地 .jar 文件；也可以打开 mods 目录直接放入文件。"
                                        : (root.isResource
                                           ? "还没有资源包。点击「添加资源包…」选择 .zip，或「导入文件夹…」选择解压好的资源包文件夹。"
                                           : "还没有光影包。点击「添加光影包…」选择 .zip，或「导入文件夹…」选择解压好的光影包文件夹。")

    function refresh() {
        root.errorText = ""
        root.notice = ""
        if (!root.files || root.instanceId.length === 0) {
            root.entries = []
            return
        }
        var list = root.files.entries(root.instanceId, root.folder)
        if (root.files.lastError) {
            root.entries = []
            root.errorText = String(root.files.lastError)
            return
        }
        root.entries = list || []
    }

    function toggle(entry) {
        if (!root.files || root.gameRunning || !entry) return
        if (root.files.setEnabled(root.instanceId, root.folder, entry.path, !entry.enabled)) {
            root.refresh()
            root.notice = (entry.enabled ? "已禁用 " : "已启用 ") + entry.displayName
        } else {
            root.errorText = root.fileError()
            root.notice = ""
        }
    }

    function addPaths(urls) {
        if (!root.files || root.gameRunning || !urls || urls.length === 0) return
        var ok = root.files.addFiles(root.instanceId, root.folder, urls)
        var failure = ok ? "" : root.fileError()
        root.refresh()
        if (ok) {
            root.notice = "已添加 " + urls.length + " 个文件"
        } else {
            root.errorText = failure.length > 0 ? failure : "添加文件失败"
        }
    }

    function importFolderPath(path) {
        if (!root.files || root.gameRunning || !path || path.length === 0) return
        var ok = root.files.importFolder(root.instanceId, root.folder, path)
        var failure = ok ? "" : root.fileError()
        root.refresh()
        if (ok) {
            root.notice = "已导入文件夹 " + path
        } else {
            root.errorText = failure.length > 0 ? failure : "导入文件夹失败"
        }
    }

    function openLocation(path) {
        if (!root.files) return
        var ok = path.length > 0 ? root.files.openFolder(root.instanceId, path)
                                 : root.files.openFolder(root.instanceId, root.folder)
        if (!ok) root.errorText = root.fileError()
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
        var failure = ok ? "" : root.fileError()
        root.pendingPath = ""
        root.pendingLabel = ""
        root.refresh()
        if (ok) {
            root.notice = "已删除 " + label
        } else {
            root.errorText = failure.length > 0 ? failure : "删除失败"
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
                text: root.sectionTitle + "（" + root.folderLabel + "/）"
                elide: Text.ElideRight
            }
            QQC2.Button {
                objectName: "fileAddButton"
                text: root.isMods ? "添加 Mod…" : (root.isResource ? "添加资源包…" : "添加光影包…")
                icon.name: "list-add"
                enabled: !root.gameRunning
                onClicked: addDialog.open()
            }
            QQC2.Button {
                objectName: "fileFolderImportButton"
                visible: !root.isMods
                text: "导入文件夹…"
                icon.name: "folder-new"
                enabled: !root.gameRunning
                onClicked: folderPickerLoader.active = true
            }
            QQC2.Button {
                objectName: "fileOpenDirButton"
                text: "打开目录"
                icon.name: "folder-open"
                onClicked: root.openLocation("")
            }
            QQC2.Button {
                objectName: "fileRefreshButton"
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
            text: root.isMods
                  ? "文件位于实例自己的 mods/ 目录。禁用会把文件名改为 .disabled，启用时恢复原名；下次启动游戏生效。"
                  : (root.isResource
                     ? "资源包位于实例自己的 resourcepacks/ 目录。禁用会把文件或文件夹改名为 .disabled，启用时恢复原名；下次启动游戏生效。"
                     : "光影包位于实例自己的 shaderpacks/ 目录。禁用会把文件或文件夹改名为 .disabled，启用时恢复原名；下次启动游戏生效。")
        }

        QQC2.Label {
            objectName: "fileRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: "游戏运行中：结束进程后才能添加、启用/禁用或删除文件，避免与游戏读写冲突。"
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
                            text: modelData.displayName
                            elide: Text.ElideMiddle
                            color: modelData.enabled ? Kirigami.Theme.textColor : Kirigami.Theme.disabledTextColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            font: Kirigami.Theme.smallFont
                            color: Kirigami.Theme.neutralTextColor
                            elide: Text.ElideRight
                            text: modelData.displayName + " · " + (modelData.isDir ? "文件夹" : root.formatSize(modelData.size))
                        }
                    }
                    QQC2.Label {
                        text: modelData.enabled ? "已启用" : "已禁用"
                        font: Kirigami.Theme.smallFont
                        color: modelData.enabled ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor
                    }
                    QQC2.Button {
                        objectName: "fileToggle-" + index
                        text: modelData.enabled ? "禁用" : "启用"
                        enabled: !root.gameRunning
                        onClicked: root.toggle(modelData)
                    }
                    QQC2.Button {
                        objectName: "fileOpen-" + index
                        text: "打开位置"
                        onClicked: root.openLocation(modelData.isDir ? modelData.path : root.folder)
                    }
                    QQC2.Button {
                        objectName: "fileDelete-" + index
                        text: "删除"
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
            text: root.errorText.length > 0 ? root.errorText : root.notice
        }
    }

    FileDialog {
        id: addDialog
        title: root.addTitle
        fileMode: FileDialog.OpenFiles
        nameFilters: root.addFilters
        onAccepted: root.addPaths(selectedFiles)
    }

    Loader {
        id: folderPickerLoader
        objectName: "fileFolderPickerLoader"
        active: false
        source: "../FolderPicker.qml"
        onLoaded: {
            item.title = root.importTitle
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
        title: "删除" + root.sectionTitle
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
                text: "确定删除「" + root.pendingLabel + "」？"
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: root.isMods
                      ? "文件会从实例的 mods/ 目录移除；共享的游戏版本和其他实例不受影响。"
                      : (root.isResource ? "资源包会从实例的 resourcepacks/ 目录移除；共享的游戏版本和其他实例不受影响。"
                                           : "光影包会从实例的 shaderpacks/ 目录移除；共享的游戏版本和其他实例不受影响。")
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "fileRemoveCancelButton"
                    text: "取消"
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "fileRemoveConfirmButton"
                    text: "删除"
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
