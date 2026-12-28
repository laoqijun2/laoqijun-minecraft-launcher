// 导入本地游戏对话框：本地游戏目录/版本文件夹或实验版压缩包；预览 → 确认 → 进度/取消 → 结果/错误。
// 只复制选定的存档、模组和配置；游戏版本、assets 与 libraries 只读复用原件，不移动原件。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

QQC2.Dialog {
    id: root
    objectName: "importDialog"

    // 由页面注入或直接取上下文属性 importer；为 null 时对话框保持空状态，按钮为空操作。
    property var controller: (typeof importer !== "undefined" ? importer : null)
    property var instancesController: (typeof instances !== "undefined" ? instances : null)

    title: "导入本地游戏"
    modal: true
    anchors.centerIn: QQC2.Overlay.overlay
    width: Math.min(Kirigami.Units.gridUnit * 35,
                    parent && parent.width > 0 ? parent.width - Kirigami.Units.gridUnit * 4
                                               : Kirigami.Units.gridUnit * 35)
    padding: Kirigami.Units.largeSpacing
    // 导入进行中不响应 Esc/外部关闭，避免在复制途中销毁对话框；先点「取消导入」再关闭。
    closePolicy: (root.controller && root.controller.importing) ? QQC2.Popup.NoAutoClose
                                                                 : QQC2.Popup.CloseOnEscape

    function statusLine() {
        if (!root.controller)
            return ""
        if (root.controller.importing)
            return root.controller.progressText
        if (root.controller.error.length > 0)
            return root.controller.error
        if (root.controller.resultText.length > 0)
            return root.controller.resultText
        return root.controller.statusText
    }

    function statusColor() {
        if (!root.controller || root.controller.importing)
            return Kirigami.Theme.neutralTextColor
        if (root.controller.error.length > 0)
            return root.controller.canceled ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.negativeTextColor
        if (root.controller.resultText.length > 0)
            return Kirigami.Theme.positiveTextColor
        return Kirigami.Theme.neutralTextColor
    }

    onClosed: {
        // 兜底：任何方式关闭时若导入仍在进行，先请求取消；已复制的临时内容会被清理。
        if (root.controller && root.controller.importing)
            root.controller.cancelImport()
    }

    contentItem: ColumnLayout {
        spacing: Kirigami.Units.largeSpacing

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            text: "只复制选定的存档、模组和配置；游戏版本、assets 与 libraries 只读复用原件，从不改动来源。"
                  + "清单外的实验版可以从官方发布的压缩包导入：包内只有版本描述时，按描述声明的来源准备必要内容。"
        }

        // ---- 来源选择 ----
        QQC2.Label { text: "导入来源" }
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.TextField {
                id: sourceField
                objectName: "importSourceField"
                Layout.fillWidth: true
                placeholderText: "选择 versions 下的版本文件夹、包含 versions 的游戏目录，或实验版 ZIP"
                text: root.controller ? root.controller.sourcePath : ""
                enabled: root.controller ? !root.controller.importing : false
                onTextEdited: {
                    if (root.controller)
                        root.controller.sourcePath = text
                }
                onAccepted: {
                    if (root.controller && !root.controller.importing)
                        root.controller.preview()
                }
            }
            QQC2.Button {
                objectName: "importBrowseButton"
                text: "选择目录"
                icon.name: "folder-open"
                enabled: root.controller ? !root.controller.importing : false
                onClicked: root.openFolderPicker()
            }
            QQC2.Button {
                objectName: "importBrowseZipButton"
                text: "选择压缩包"
                icon.name: "application-zip"
                enabled: root.controller ? !root.controller.importing : false
                onClicked: zipDialog.open()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Button {
                objectName: "importPreviewButton"
                text: "预览"
                icon.name: "view-refresh"
                enabled: root.controller ? !root.controller.importing : false
                onClicked: {
                    if (root.controller)
                        root.controller.preview()
                }
            }
            QQC2.ComboBox {
                id: versionCombo
                objectName: "importVersionCombo"
                visible: root.controller ? (root.controller.versions.length > 1 && !root.controller.importing) : false
                Layout.preferredWidth: Kirigami.Units.gridUnit * 14
                model: root.controller ? root.controller.versions.map(function(v) { return v.split("/").pop() }) : []
                currentIndex: root.controller ? root.controller.versions.indexOf(root.controller.selectedVersion) : -1
                onActivated: {
                    if (!root.controller || versionCombo.currentIndex < 0)
                        return
                    root.controller.chooseVersion(root.controller.versions[versionCombo.currentIndex])
                }
            }
            Item { Layout.fillWidth: true }
        }

        // ---- 预览摘要与可导入判断 ----
        QQC2.Label {
            objectName: "importSummary"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: text.length > 0
            color: Kirigami.Theme.textColor
            text: root.controller ? root.controller.summary : ""
        }
        QQC2.Label {
            objectName: "importProblems"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: text.length > 0
            color: !root.controller ? Kirigami.Theme.neutralTextColor
                   : root.controller.problemsLevel === 2 ? Kirigami.Theme.negativeTextColor
                   : root.controller.problemsLevel === 1 ? Kirigami.Theme.positiveTextColor
                   : Kirigami.Theme.neutralTextColor
            text: root.controller ? root.controller.problemsText : ""
        }
        QQC2.Label {
            objectName: "importHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: root.controller ? (!root.controller.previewReady && root.controller.problemsText.length === 0 && !root.controller.importing) : true
            color: Kirigami.Theme.neutralTextColor
            text: "点「预览」查看这个来源的可导入内容；确认后点「开始导入」。"
        }

        // ---- 将复制/只读复用的项 ----
        QQC2.ScrollView {
            id: itemsScroll
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(itemsColumn.implicitHeight, Kirigami.Units.gridUnit * 12)
            visible: root.controller ? root.controller.items.length > 0 : false
            clip: true
            QQC2.ScrollBar.vertical.policy: QQC2.ScrollBar.AsNeeded
            QQC2.ScrollBar.horizontal.policy: QQC2.ScrollBar.AlwaysOff
            ColumnLayout {
                id: itemsColumn
                width: itemsScroll.availableWidth
                spacing: Kirigami.Units.smallSpacing
                Repeater {
                    model: root.controller ? root.controller.items : []
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.CheckBox {
                            visible: modelData.writable
                            checked: modelData.checked
                            enabled: root.controller ? !root.controller.importing : false
                            onToggled: {
                                if (root.controller)
                                    root.controller.setItemSelected(modelData.relativePath, checked)
                            }
                        }
                        QQC2.Label {
                            text: (modelData.writable ? "复制" : "只读复用") + " · " + modelData.kindName
                            color: modelData.writable ? Kirigami.Theme.textColor : Kirigami.Theme.neutralTextColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            color: Kirigami.Theme.textColor
                            text: modelData.relativePath
                        }
                        QQC2.Label {
                            color: Kirigami.Theme.neutralTextColor
                            text: modelData.sizeText
                        }
                    }
                }
            }
        }

        // ---- 目标实例名称 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label { text: "目标实例名称" }
            QQC2.TextField {
                id: nameField
                objectName: "importNameField"
                Layout.fillWidth: true
                placeholderText: root.controller && root.controller.previewVersion.length > 0
                                 ? "留空则使用版本号 " + root.controller.previewVersion
                                 : "留空则使用版本号"
                text: root.controller ? root.controller.targetName : ""
                enabled: root.controller ? (!root.controller.importing && root.controller.previewReady) : false
                onTextEdited: {
                    if (root.controller)
                        root.controller.targetName = text
                }
            }
        }

        // ---- 进度 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.controller ? root.controller.importing : false
            QQC2.BusyIndicator {
                // 跟随所在 RowLayout 的 visible；直接写 running: visible 会绑定到指示器自身（恒为 true），
                // 导致对话框关闭时仍持续动画、空闲 CPU 升高。
                running: parent.visible
                implicitWidth: Kirigami.Units.gridUnit
                implicitHeight: Kirigami.Units.gridUnit
            }
            QQC2.ProgressBar {
                Layout.fillWidth: true
                visible: root.controller ? root.controller.progressTotal > 0 : false
                from: 0
                to: root.controller ? Math.max(1, root.controller.progressTotal) : 1
                value: root.controller ? root.controller.progressCurrent : 0
            }
            Item { Layout.fillWidth: true }
        }

        // ---- 状态 / 结果 / 错误 ----
        QQC2.Label {
            objectName: "importStatusText"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: root.statusColor()
            text: root.statusLine()
        }
        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: root.controller ? root.controller.importing : false
            color: Kirigami.Theme.neutralTextColor
            text: "导入进行中；关闭前请先点「取消导入」。已复制的临时内容会被清理，原件不受影响。"
        }
    }

    footer: RowLayout {
        spacing: Kirigami.Units.smallSpacing
        Item { Layout.fillWidth: true }
        QQC2.Button {
            objectName: "importCancelButton"
            text: root.controller && root.controller.importing
                  ? "取消导入"
                  : (root.controller && root.controller.imported ? "完成" : "关闭")
            onClicked: {
                if (root.controller && root.controller.importing)
                    root.controller.cancelImport()
                else
                    root.close()
            }
        }
        QQC2.Button {
            objectName: "importStartButton"
            text: "开始导入"
            highlighted: true
            visible: root.controller ? (!root.controller.imported && !root.controller.importing) : false
            enabled: root.controller ? root.controller.canImport : false
            onClicked: {
                if (root.controller)
                    root.controller.startImport()
            }
        }
    }

    // 目录选择器按需加载：点「选择目录」才创建，关闭即卸载（释放 FolderListModel 等）；
    // 确认后先回填来源再预览，取消不改来源、不触发预览。压缩包仍用系统文件选择器（FileDialog）。
    function openFolderPicker() {
        if (folderPickerLoader.item && folderPickerLoader.item.opened)
            return
        folderPickerLoader.active = true
    }
    Loader {
        id: folderPickerLoader
        objectName: "importFolderPickerLoader"
        active: false
        source: "../FolderPicker.qml"
        onLoaded: {
            var start = sourceField.text.trim()
            if (start.length === 0 && root.controller)
                start = root.controller.sourcePath ? root.controller.sourcePath : ""
            item.title = "选择版本文件夹或游戏目录"
            item.initialPath = start ? start : ""
            item.directoryChosen.connect(function(path) {
                if (!root.controller)
                    return
                root.controller.sourcePath = path
                root.controller.preview()
            })
            item.open()
        }
        Connections {
            target: folderPickerLoader.item
            enabled: folderPickerLoader.item !== null
            function onClosed() { folderPickerLoader.active = false }
        }
    }
    FileDialog {
        id: zipDialog
        title: "选择实验版压缩包"
        nameFilters: ["Minecraft 实验版包 (*.zip)", "所有文件 (*)"]
        onAccepted: {
            if (!root.controller)
                return
            root.controller.sourcePath = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
            root.controller.preview()
        }
    }

    Connections {
        target: root.controller
        function onSourcePathChanged() {
            if (root.controller && sourceField.text !== root.controller.sourcePath)
                sourceField.text = root.controller.sourcePath
        }
        function onTargetNameChanged() {
            if (root.controller && nameField.text !== root.controller.targetName)
                nameField.text = root.controller.targetName
        }
    }
}
