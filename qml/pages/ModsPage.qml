pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

// 模组页（工单 06）：选择实例 → 选择要添加的模组 JAR → 查询 Fabric API 等前置库
// （Modrinth 官方，核对 SHA1/大小）→ 预览 → 补齐到实例 mods 目录。
// 只读实例信息；预览不修改实例；所有状态与结果来自 ModsController。
Kirigami.ScrollablePage {
    id: root
    objectName: "page-mods"
    title: qsTrId("home.nav.mods")

    // 上下文属性 mods（ModsController）、app（AppController）；独立测试可注入假对象。
    property var ctrl: (typeof mods !== "undefined" ? mods : null)
    property var appController: (typeof app !== "undefined" ? app : null)

    function localPath(url) {
        var text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function selectedInstanceIndex() {
        if (!root.ctrl) return -1
        var options = root.ctrl.instanceOptions
        for (var index = 0; index < options.length; ++index) {
            if (options[index].id === root.ctrl.currentInstanceId)
                return index
        }
        return -1
    }

    function syncInstanceCombo() {
        var index = root.selectedInstanceIndex()
        if (instanceCombo.currentIndex !== index)
            instanceCombo.currentIndex = index
    }

    function navigateTo(page) {
        if (root.appController && typeof root.appController.navigate === "function")
            root.appController.navigate(page)
    }


    function stateColor(state) {
        if (state === "satisfied" || state === "ready")
            return Kirigami.Theme.positiveTextColor
        if (state === "conflict" || state === "incompatible" || state === "invalid")
            return Kirigami.Theme.negativeTextColor
        if (state === "missing")
            return Kirigami.Theme.highlightColor
        return Kirigami.Theme.neutralTextColor
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: Kirigami.Units.largeSpacing

        // ---- 空态：还没有实例 ----
        Kirigami.AbstractCard {
            objectName: "modsEmptyCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && !root.ctrl.hasInstances
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Icon {
                    Layout.alignment: Qt.AlignHCenter
                    source: "application-x-executable"
                    implicitWidth: Kirigami.Units.iconSizes.huge
                    implicitHeight: Kirigami.Units.iconSizes.huge
                    color: Kirigami.Theme.neutralTextColor
                }
                Kirigami.Heading {
                    Layout.alignment: Qt.AlignHCenter
                    level: 2
                    text: qsTrId("home.common.noInstances")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    objectName: "modsEmptyLabel"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.mods.empty.note")
                }
                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "goHomeButton"
                        text: qsTrId("home.mods.goHome")
                        onClicked: root.navigateTo("home")
                    }
                    QQC2.Button {
                        objectName: "goDownloadButton"
                        text: qsTrId("home.common.goToDownload")
                        highlighted: true
                        onClicked: root.navigateTo("download")
                    }
                }
            }
        }

        // ---- 选择实例 ----
        Kirigami.AbstractCard {
            objectName: "modsInstanceCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && root.ctrl.hasInstances
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("home.mods.instance.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Button {
                        objectName: "refreshInstancesButton"
                        text: qsTrId("home.mods.instance.refresh")
                        enabled: root.ctrl !== null && !root.ctrl.busy
                        onClicked: if (root.ctrl) root.ctrl.refresh()
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.mods.instance.note")
                }
                QQC2.ComboBox {
                    id: instanceCombo
                    objectName: "instanceCombo"
                    Layout.fillWidth: true
                    model: root.ctrl ? root.ctrl.instanceOptions : []
                    textRole: "label"
                    valueRole: "id"
                    currentIndex: root.selectedInstanceIndex()
                    enabled: root.ctrl !== null && !root.ctrl.busy
                    onActivated: {
                        if (root.ctrl) root.ctrl.selectInstance(currentValue)
                        root.syncInstanceCombo()
                    }
                }
                QQC2.Label {
                    objectName: "instanceTargetLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl
                          ? Format.formatArgs(qsTrId("home.mods.instance.target"), [
                                root.ctrl.gameVersion !== "" ? root.ctrl.gameVersion : qsTrId("home.common.unknown"),
                                root.ctrl.loaderName !== "" ? root.ctrl.loaderName : qsTrId("home.common.unknown"),
                                root.ctrl.javaText
                            ])
                          : ""
                }
                QQC2.Label {
                    objectName: "modsDirectoryLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? qsTrId("home.mods.instance.modsDir").arg(root.ctrl.modsDirectory) : ""
                }
                QQC2.Label {
                    objectName: "versionDirectoryLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? qsTrId("home.mods.instance.versionDir").arg(root.ctrl.versionDirectory) : ""
                }
            }
        }

        // ---- 选择要添加的模组 ----
        Kirigami.AbstractCard {
            objectName: "modFilesCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && root.ctrl.hasInstances
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 2
                    text: qsTrId("home.mods.files.title")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                text: qsTrId("home.mods.files.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "selectModsButton"
                        text: qsTrId("home.mods.files.select")
                        enabled: root.ctrl !== null && !root.ctrl.busy
                        onClicked: modFileDialog.open()
                    }
                    QQC2.Button {
                        objectName: "clearModsButton"
                        text: qsTrId("home.mods.files.clear")
                        enabled: root.ctrl !== null && !root.ctrl.busy && root.ctrl.modFileCount > 0
                        onClicked: if (root.ctrl) root.ctrl.clearModFiles()
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "modFileCountLabel"
                        color: Kirigami.Theme.neutralTextColor
                        text: root.ctrl ? qsTrId("home.mods.files.count").arg(root.ctrl.modFileCount) : ""
                    }
                }
                QQC2.Label {
                    objectName: "modFilesEmptyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: root.ctrl !== null && root.ctrl.modFileCount === 0
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.mods.files.empty")
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Repeater {
                        model: root.ctrl ? root.ctrl.modFiles : []
                        delegate: RowLayout {
                            id: modFileRow
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            objectName: "modFileRow-" + modFileRow.modelData.fileName
                            Kirigami.Icon {
                                source: "application-x-archive"
                                implicitWidth: Kirigami.Units.iconSizes.small
                                implicitHeight: Kirigami.Units.iconSizes.small
                                color: Kirigami.Theme.neutralTextColor
                            }
                            QQC2.Label {
                                objectName: "modFileNameLabel"
                                Layout.fillWidth: true
                                elide: Text.ElideMiddle
                                color: Kirigami.Theme.textColor
                                text: modelData.fileName
                                QQC2.ToolTip.visible: modNameHover.hovered
                                QQC2.ToolTip.text: modelData.path
                                HoverHandler { id: modNameHover }
                            }
                            QQC2.Button {
                                objectName: "removeModFileButton"
                                text: qsTrId("home.common.remove")
                                enabled: root.ctrl !== null && !root.ctrl.busy
                                onClicked: if (root.ctrl) root.ctrl.removeModFile(modelData.path)
                            }
                        }
                    }
                }
            }
        }

        // ---- 操作按钮 ----
        RowLayout {
            objectName: "modsActionsRow"
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.ctrl !== null && root.ctrl.hasInstances
            QQC2.Button {
                objectName: "queryButton"
                text: qsTrId("home.mods.action.query")
                highlighted: root.ctrl ? root.ctrl.state !== "preview" : false
                enabled: root.ctrl !== null && !root.ctrl.busy && root.ctrl.modFileCount > 0
                onClicked: if (root.ctrl) root.ctrl.query()
            }
            QQC2.Button {
                objectName: "startModsButton"
                text: qsTrId("home.mods.action.install")
                highlighted: true
                enabled: root.ctrl !== null && root.ctrl.canInstall
                onClicked: if (root.ctrl) root.ctrl.start()
            }
            QQC2.Button {
                objectName: "cancelModsButton"
                text: qsTrId("home.common.cancel")
                visible: root.ctrl !== null && root.ctrl.busy
                onClicked: if (root.ctrl) root.ctrl.cancel()
            }
            QQC2.Button {
                objectName: "retryModsButton"
                text: qsTrId("home.common.retry")
                visible: root.ctrl !== null
                         && (root.ctrl.state === "error" || root.ctrl.state === "cancelled")
                enabled: root.ctrl !== null && !root.ctrl.busy
                onClicked: if (root.ctrl) root.ctrl.retry()
            }
            Item { Layout.fillWidth: true }
        }

        // ---- 进度 ----
        Kirigami.AbstractCard {
            objectName: "modsProgressCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && root.ctrl.busy
            contentItem: RowLayout {
                spacing: Kirigami.Units.smallSpacing
                QQC2.BusyIndicator {
                    objectName: "modsBusyIndicator"
                    running: parent.visible
                    implicitWidth: Kirigami.Units.iconSizes.smallMedium
                    implicitHeight: Kirigami.Units.iconSizes.smallMedium
                }
                QQC2.Label {
                    objectName: "modsProgressLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? root.ctrl.progressText : ""
                }
            }
        }

        // ---- 状态提示 ----
        QQC2.Label {
            objectName: "modsHintLabel"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: root.ctrl !== null && root.ctrl.hasInstances
                     && root.ctrl.installBlockedReason !== ""
                     && root.ctrl.state !== "error"
            color: Kirigami.Theme.neutralTextColor
            text: root.ctrl ? root.ctrl.installBlockedReason : ""
        }

        // ---- 错误态 ----
        Kirigami.AbstractCard {
            objectName: "modsErrorCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && root.ctrl.state === "error" && root.ctrl.errorText !== ""
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: "dialog-warning"
                        implicitWidth: Kirigami.Units.iconSizes.smallMedium
                        implicitHeight: Kirigami.Units.iconSizes.smallMedium
                        color: Kirigami.Theme.negativeTextColor
                    }
                    QQC2.Label {
                        objectName: "modsErrorLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.negativeTextColor
                        text: root.ctrl ? root.ctrl.errorText : ""
                    }
                }
                QQC2.Label {
                    objectName: "modsErrorSuggestionLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    visible: root.ctrl !== null && root.ctrl.errorSuggestion !== ""
                    text: root.ctrl && root.ctrl.errorSuggestion !== ""
                          ? qsTrId("home.common.recoverySuggestion").arg(root.ctrl.errorSuggestion) : ""
                }
            }
        }

        // ---- 预览 ----
        Kirigami.AbstractCard {
            objectName: "previewCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && root.ctrl.previewItems.length > 0
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("home.mods.preview.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    Rectangle {
                        radius: Kirigami.Units.cornerRadius
                        color: root.ctrl && root.ctrl.state === "preview" && !root.ctrl.canInstall
                               ? Kirigami.Theme.negativeBackgroundColor
                               : Kirigami.Theme.highlightColor
                        implicitWidth: previewStateBadge.implicitWidth + Kirigami.Units.largeSpacing
                        implicitHeight: previewStateBadge.implicitHeight + Kirigami.Units.smallSpacing
                        QQC2.Label {
                            id: previewStateBadge
                            objectName: "previewStateBadge"
                            anchors.centerIn: parent
                            color: root.ctrl && root.ctrl.state === "preview" && !root.ctrl.canInstall
                                   ? Kirigami.Theme.negativeTextColor
                                   : Kirigami.Theme.highlightedTextColor
                            text: {
                                if (!root.ctrl) return ""
                                if (root.ctrl.state === "preview") return root.ctrl.canInstall ? qsTrId("home.mods.state.pendingInstall") : qsTrId("home.mods.state.needsAttention")
                                if (root.ctrl.state === "ready") return qsTrId("home.mods.state.ready")
                                if (root.ctrl.state === "done") return qsTrId("home.mods.state.done")
                                if (root.ctrl.state === "cancelled") return qsTrId("home.mods.state.cancelled")
                                if (root.ctrl.state === "installing") return qsTrId("home.mods.state.installing")
                                return ""
                            }
                        }
                    }
                }
                QQC2.Label {
                    objectName: "previewSummaryLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? root.ctrl.previewSummary : ""
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Repeater {
                        model: root.ctrl ? root.ctrl.previewItems : []
                        delegate: Kirigami.AbstractCard {
                            id: previewItemCard
                            required property var modelData
                            objectName: "previewItemRow-" + previewItemCard.modelData.id
                            Layout.fillWidth: true
                            contentItem: ColumnLayout {
                                spacing: Kirigami.Units.smallSpacing
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Kirigami.Units.smallSpacing
                                    QQC2.Label {
                                        objectName: "previewItemName"
                                        font.bold: true
                                        color: Kirigami.Theme.textColor
                                        text: modelData.name
                                    }
                                    QQC2.Label {
                                        objectName: "previewItemRole"
                                        color: Kirigami.Theme.neutralTextColor
                                        text: modelData.roleLabel
                                    }
                                    Item { Layout.fillWidth: true }
                                    Rectangle {
                                        radius: Kirigami.Units.cornerRadius
                                        color: Kirigami.Theme.alternateBackgroundColor
                                        border.width: 1
                                        border.color: root.stateColor(modelData.state)
                                        implicitWidth: stateLabel.implicitWidth + Kirigami.Units.largeSpacing
                                        implicitHeight: stateLabel.implicitHeight + Kirigami.Units.smallSpacing
                                        QQC2.Label {
                                            id: stateLabel
                                            objectName: "previewItemState"
                                            anchors.centerIn: parent
                                            text: modelData.stateLabel
                                            color: root.stateColor(modelData.state)
                                            font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                        }
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Kirigami.Units.largeSpacing
                                    QQC2.Label {
                                        objectName: "previewItemVersion"
                                        visible: modelData.version !== ""
                                        color: Kirigami.Theme.textColor
                                        text: qsTrId("home.mods.preview.version").arg(modelData.version)
                                    }
                                    QQC2.Label {
                                        objectName: "previewItemSize"
                                        visible: modelData.sizeText !== ""
                                        color: Kirigami.Theme.textColor
                                        text: qsTrId("home.mods.preview.size").arg(modelData.sizeText)
                                    }
                                    QQC2.Label {
                                        objectName: "previewItemSource"
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                        color: Kirigami.Theme.neutralTextColor
                                        text: modelData.source
                                    }
                                }
                                QQC2.Label {
                                    objectName: "previewItemNote"
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    visible: modelData.note !== ""
                                    color: modelData.blocking ? Kirigami.Theme.negativeTextColor
                                                              : Kirigami.Theme.neutralTextColor
                                    text: modelData.note
                                }
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    visible: modelData.constraintsText !== ""
                                             || modelData.requiredByText !== ""
                                    text: {
                                        var requiredBy = modelData.requiredByText
                                        var constraints = modelData.constraintsText
                                        if (requiredBy !== "" && constraints !== "")
                                            return Format.formatArgs(qsTrId("home.mods.preview.requiredByAndConstraints"), [requiredBy, constraints])
                                        if (requiredBy !== "")
                                            return qsTrId("home.mods.preview.requiredBy").arg(requiredBy) + "  "
                                        if (constraints !== "")
                                            return qsTrId("home.mods.preview.constraints").arg(constraints)
                                        return ""
                                    }
                                }
                            }
                        }
                    }
                }
                QQC2.Label {
                    objectName: "previewNotesLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: root.ctrl !== null && root.ctrl.previewNotes.length > 0
                    color: Kirigami.Theme.neutralTextColor
                    text: {
                        if (!root.ctrl || root.ctrl.previewNotes.length === 0) return ""
                        return qsTrId("home.mods.preview.notes").arg(root.ctrl.previewNotes.join("\n· "))
                    }
                }
            }
        }

        // ---- 结果 ----
        Kirigami.AbstractCard {
            objectName: "resultCard"
            Layout.fillWidth: true
            visible: root.ctrl !== null && root.ctrl.resultText !== ""
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: root.ctrl && root.ctrl.state === "done" ? "dialog-ok" : "dialog-information"
                        implicitWidth: Kirigami.Units.iconSizes.smallMedium
                        implicitHeight: Kirigami.Units.iconSizes.smallMedium
                        color: root.ctrl && root.ctrl.state === "done"
                               ? Kirigami.Theme.positiveTextColor
                               : Kirigami.Theme.neutralTextColor
                    }
                    QQC2.Label {
                        objectName: "resultTextLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: root.ctrl && root.ctrl.state === "done"
                               ? Kirigami.Theme.positiveTextColor
                               : Kirigami.Theme.textColor
                        text: root.ctrl ? root.ctrl.resultText : ""
                    }
                }
                QQC2.Label {
                    objectName: "resultCountsLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    visible: root.ctrl !== null && root.ctrl.state === "done"
                    text: root.ctrl
                          ? Format.formatArgs(qsTrId("home.mods.result.counts"), [root.ctrl.addedCount, root.ctrl.downloadedCount, root.ctrl.reusedCount])
                          : ""
                }
                QQC2.Label {
                    objectName: "resultFilesLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    visible: root.ctrl !== null && root.ctrl.addedFiles.length > 0
                    text: root.ctrl && root.ctrl.addedFiles.length > 0
                          ? qsTrId("home.mods.result.files").arg(root.ctrl.addedFiles.join(qsTrId("app.separator.list"))) : ""
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "requeryButton"
                        text: qsTrId("home.mods.action.requery")
                        enabled: root.ctrl !== null && !root.ctrl.busy
                        onClicked: if (root.ctrl) root.ctrl.query()
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }
    }

    FileDialog {
        id: modFileDialog
        objectName: "modFileDialog"
        title: qsTrId("home.mods.files.dialogTitle")
        fileMode: FileDialog.OpenFiles
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("home.mods.files.filter.fabric"), qsTrId("home.mods.files.filter.all")]
        onAccepted: {
            var paths = []
            for (var index = 0; index < selectedFiles.length; ++index)
                paths.push(root.localPath(selectedFiles[index]))
            if (root.ctrl && paths.length > 0)
                root.ctrl.setModFiles(paths)
        }
    }

    Connections {
        target: root.ctrl
        function onCurrentInstanceChanged() { root.syncInstanceCombo() }
        function onInstancesChanged() { root.syncInstanceCombo() }
    }

    Component.onCompleted: {
        if (root.ctrl && typeof root.ctrl.refresh === "function")
            root.ctrl.refresh()
        root.syncInstanceCombo()
    }
}