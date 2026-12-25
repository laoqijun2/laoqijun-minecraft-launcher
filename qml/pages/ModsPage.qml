pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

// 模组页（工单 06）：选择实例 → 选择要添加的模组 JAR → 查询 Fabric API 等前置库
// （Modrinth 官方，核对 SHA1/大小）→ 预览 → 补齐到实例 mods 目录。
// 只读实例信息；预览不修改实例；所有状态与结果来自 ModsController。
Kirigami.ScrollablePage {
    id: root
    objectName: "page-mods"
    title: "模组"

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
                    text: "还没有游戏实例"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    objectName: "modsEmptyLabel"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "前置库补齐需要一个带 Fabric Loader 的游戏实例。请先到首页或下载页安装版本、创建或导入实例，再回来添加模组。"
                }
                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "goHomeButton"
                        text: "去首页"
                        onClicked: root.navigateTo("home")
                    }
                    QQC2.Button {
                        objectName: "goDownloadButton"
                        text: "去下载版本"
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
                        text: "选择实例"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Button {
                        objectName: "refreshInstancesButton"
                        text: "刷新实例列表"
                        enabled: root.ctrl !== null && !root.ctrl.busy
                        onClicked: if (root.ctrl) root.ctrl.refresh()
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "模组和前置库只会写入所选实例自己的 mods 目录；共享的游戏版本与其它实例不受影响。"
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
                          ? "游戏版本：" + (root.ctrl.gameVersion !== "" ? root.ctrl.gameVersion : "未知")
                            + " · 加载器：" + (root.ctrl.loaderName !== "" ? root.ctrl.loaderName : "未知")
                            + " · " + root.ctrl.javaText
                          : ""
                }
                QQC2.Label {
                    objectName: "modsDirectoryLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? "mods 目录：" + root.ctrl.modsDirectory : ""
                }
                QQC2.Label {
                    objectName: "versionDirectoryLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? "版本目录：" + root.ctrl.versionDirectory : ""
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
                    text: "要添加的模组"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "选择要添加的模组 JAR（例如 AppleSkin.jar）。启动器会读取其中的 fabric.mod.json，"
                          + "查询并补齐 Fabric API 等前置库（Modrinth 官方发布，核对 SHA1 与大小）；"
                          + "已有同名但内容不同的文件会被列为冲突，不会覆盖。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "selectModsButton"
                        text: "选择模组文件…"
                        enabled: root.ctrl !== null && !root.ctrl.busy
                        onClicked: modFileDialog.open()
                    }
                    QQC2.Button {
                        objectName: "clearModsButton"
                        text: "清空选择"
                        enabled: root.ctrl !== null && !root.ctrl.busy && root.ctrl.modFileCount > 0
                        onClicked: if (root.ctrl) root.ctrl.clearModFiles()
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "modFileCountLabel"
                        color: Kirigami.Theme.neutralTextColor
                        text: root.ctrl ? "已选 " + root.ctrl.modFileCount + " 个文件" : ""
                    }
                }
                QQC2.Label {
                    objectName: "modFilesEmptyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: root.ctrl !== null && root.ctrl.modFileCount === 0
                    color: Kirigami.Theme.neutralTextColor
                    text: "尚未选择模组文件 · 点击「选择模组文件…」挑选要添加的 .jar。"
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
                                text: "移除"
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
                text: "查询前置库"
                highlighted: root.ctrl ? root.ctrl.state !== "preview" : false
                enabled: root.ctrl !== null && !root.ctrl.busy && root.ctrl.modFileCount > 0
                onClicked: if (root.ctrl) root.ctrl.query()
            }
            QQC2.Button {
                objectName: "startModsButton"
                text: "补齐到实例"
                highlighted: true
                enabled: root.ctrl !== null && root.ctrl.canInstall
                onClicked: if (root.ctrl) root.ctrl.start()
            }
            QQC2.Button {
                objectName: "cancelModsButton"
                text: "取消"
                visible: root.ctrl !== null && root.ctrl.busy
                onClicked: if (root.ctrl) root.ctrl.cancel()
            }
            QQC2.Button {
                objectName: "retryModsButton"
                text: "重试"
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
                          ? "恢复建议：" + root.ctrl.errorSuggestion : ""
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
                        text: "前置库预览"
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
                                if (root.ctrl.state === "preview") return root.ctrl.canInstall ? "待补齐" : "有待处理项"
                                if (root.ctrl.state === "ready") return "已就绪"
                                if (root.ctrl.state === "done") return "已补齐"
                                if (root.ctrl.state === "cancelled") return "已取消"
                                if (root.ctrl.state === "installing") return "补齐中"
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
                                        text: "版本：" + modelData.version
                                    }
                                    QQC2.Label {
                                        objectName: "previewItemSize"
                                        visible: modelData.sizeText !== ""
                                        color: Kirigami.Theme.textColor
                                        text: "大小：" + modelData.sizeText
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
                                    color: Kirigami.Theme.neutralTextColor
                                    text: (modelData.requiredByText !== "" ? "被依赖：" + modelData.requiredByText + "  " : "")
                                          + (modelData.constraintsText !== "" ? "约束：" + modelData.constraintsText : "")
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
                        return "说明：\n· " + root.ctrl.previewNotes.join("\n· ")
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
                          ? "新增 " + root.ctrl.addedCount + " 个文件 · 其中下载前置库 "
                            + root.ctrl.downloadedCount + " 个 · 复用 " + root.ctrl.reusedCount + " 个"
                          : ""
                }
                QQC2.Label {
                    objectName: "resultFilesLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    visible: root.ctrl !== null && root.ctrl.addedFiles.length > 0
                    text: root.ctrl && root.ctrl.addedFiles.length > 0
                          ? "已写入：" + root.ctrl.addedFiles.join("、") : ""
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "requeryButton"
                        text: "重新查询"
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
        title: "选择要添加的模组"
        fileMode: FileDialog.OpenFiles
        nameFilters: ["Fabric 模组 (*.jar)", "所有文件 (*)"]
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
