// 截图分区：以真实缩略图网格预览实例 screenshots/ 目录里的图片（png/jpg），
// 点击图片可放大预览，支持打开文件、打开截图目录、刷新与删除（二次确认）。
// 缩略图直接从本地文件读取（file:// URL），不上传；游戏运行中禁止删除。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

InstancePane {
    id: root
    objectName: "instancePane-screenshots"

    property var shots: []
    property var previewShot: null
    property var noticeSpec: null
    property string noticeRaw: ""
    // 局部提示/错误与文件服务错误快照都依赖 localeRevision 重算；语言热切换只重渲染文本，
    // 不重读截图/不改缩略图列表/预览或选中项。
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
            root.shots = []
            return
        }
        var list = root.files.screenshots(root.instanceId)
        if (root.files.lastError) {
            root.shots = []
            root.setFileError("")
            return
        }
        root.shots = list || []
    }

    function openDirectory() {
        if (!root.files) return
        if (!root.files.openFolder(root.instanceId, "screenshots"))
            root.setFileError("")
    }

    function openShot(entry) {
        if (!root.files || !entry) return
        if (!root.files.openPath(root.instanceId, entry.path))
            root.setFileError("")
    }

    function showPreview(entry) {
        if (!entry) return
        root.previewShot = entry
        previewDialog.open()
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
        if (root.previewShot && root.previewShot.name === name) {
            root.previewShot = null
            previewDialog.close()
        }
        root.refresh()
        if (ok)
            root.setNotice(function() { return qsTrId("files.shots.notice.removed").arg(name) })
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
                text: qsTrId("files.shots.heading")
            }
            QQC2.Button {
                objectName: "screenshotOpenDirButton"
                text: qsTrId("files.shots.openDir")
                icon.name: "folder-open"
                onClicked: root.openDirectory()
            }
            QQC2.Button {
                objectName: "screenshotRefreshButton"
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
            text: qsTrId("files.shots.intro")
        }

        QQC2.Label {
            objectName: "screenshotRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: qsTrId("files.shots.runningHint")
        }

        QQC2.Label {
            objectName: "screenshotEmptyLabel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            visible: root.shots.length === 0
            text: qsTrId("files.shots.empty")
        }

        GridView {
            id: shotGrid
            objectName: "screenshotGrid"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            visible: root.shots.length > 0
            cellWidth: Kirigami.Units.gridUnit * 11.5
            cellHeight: Kirigami.Units.gridUnit * 12.5
            model: root.shots
            delegate: Rectangle {
                width: shotGrid.cellWidth - Kirigami.Units.smallSpacing
                height: shotGrid.cellHeight - Kirigami.Units.smallSpacing
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: shotMouse.containsMouse ? Kirigami.Theme.highlightColor : Kirigami.Theme.backgroundColor

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.smallSpacing
                    spacing: Kirigami.Units.smallSpacing / 2

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: Kirigami.Units.gridUnit * 6.5
                        radius: Kirigami.Units.smallSpacing
                        color: Kirigami.Theme.backgroundColor
                        clip: true
                        Image {
                            id: thumb
                            objectName: "screenshotThumb-" + index
                            anchors.fill: parent
                            source: modelData.url ? String(modelData.url) : ""
                            sourceSize: Qt.size(320, 200)
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: false
                        }
                        QQC2.Label {
                            anchors.centerIn: parent
                            visible: thumb.status === Image.Error
                            text: qsTrId("files.shots.preview.error")
                            font: Kirigami.Theme.smallFont
                            color: Kirigami.Theme.neutralTextColor
                        }
                        MouseArea {
                            id: shotMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.showPreview(modelData)
                        }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: modelData.name ? String(modelData.name) : ""
                        elide: Text.ElideMiddle
                        color: Kirigami.Theme.textColor
                        font: Kirigami.Theme.smallFont
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        elide: Text.ElideRight
                        text: modelData.width > 0
                              ? Format.formatArgs(qsTrId("files.shots.meta.withSize"), [modelData.width, modelData.height, root.formatSize(modelData.size), root.formatTime(modelData.modifiedMs)])
                              : Format.formatArgs(qsTrId("files.shots.meta"), [root.formatSize(modelData.size), root.formatTime(modelData.modifiedMs)])
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "screenshotPreview-" + index
                            Layout.fillWidth: true
                            text: qsTrId("files.shots.preview.zoom")
                            onClicked: root.showPreview(modelData)
                        }
                        QQC2.Button {
                            objectName: "screenshotOpen-" + index
                            text: qsTrId("files.common.open")
                            onClicked: root.openShot(modelData)
                        }
                        QQC2.Button {
                            objectName: "screenshotDelete-" + index
                            text: qsTrId("files.common.delete")
                            enabled: !root.gameRunning
                            onClicked: root.askRemove(modelData)
                        }
                    }
                }
            }
        }

        QQC2.Label {
            objectName: "screenshotStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WrapAnywhere
            font: Kirigami.Theme.smallFont
            color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            visible: root.errorText.length > 0 || root.notice.length > 0
            textFormat: Text.PlainText
            text: root.errorText.length > 0 ? root.errorText : root.notice
        }
    }

    // 放大预览：真实读取原图；可打开文件或删除。
    QQC2.Dialog {
        id: previewDialog
        objectName: "screenshotPreviewDialog"
        title: root.previewShot ? String(root.previewShot.name || qsTrId("files.shots.preview.title")) : qsTrId("files.shots.preview.title")
        modal: true
        anchors.centerIn: QQC2.Overlay.overlay
        closePolicy: QQC2.Popup.CloseOnEscape
        width: Math.min(Kirigami.Units.gridUnit * 44, parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 44)
        height: Math.min(Kirigami.Units.gridUnit * 36, parent ? parent.height - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 36)
        padding: Kirigami.Units.largeSpacing
        contentItem: ColumnLayout {
            spacing: Kirigami.Units.smallSpacing
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Kirigami.Units.smallSpacing
                color: Kirigami.Theme.backgroundColor
                clip: true
                Image {
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.smallSpacing
                    source: root.previewShot && root.previewShot.url ? String(root.previewShot.url) : ""
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    cache: false
                }
            }
            QQC2.Label {
                objectName: "screenshotPreviewCaption"
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                font: Kirigami.Theme.smallFont
                color: Kirigami.Theme.neutralTextColor
                textFormat: Text.PlainText
                text: root.previewShot
                      ? (root.previewShot.width > 0
                         ? Format.formatArgs(qsTrId("files.shots.caption.withSize"), [String(root.previewShot.name || ""), root.previewShot.width, root.previewShot.height, root.formatSize(root.previewShot.size), root.formatTime(root.previewShot.modifiedMs)])
                         : Format.formatArgs(qsTrId("files.shots.caption"), [String(root.previewShot.name || ""), root.formatSize(root.previewShot.size), root.formatTime(root.previewShot.modifiedMs)]))
                      : ""
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                QQC2.Button {
                    objectName: "screenshotPreviewOpenButton"
                    text: qsTrId("files.shots.preview.openWithDefault")
                    icon.name: "document-open"
                    enabled: root.previewShot !== null
                    onClicked: if (root.previewShot) root.openShot(root.previewShot)
                }
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "screenshotPreviewCloseButton"
                    text: qsTrId("files.common.close")
                    onClicked: previewDialog.close()
                }
            }
        }
    }

    QQC2.Dialog {
        id: removeDialog
        objectName: "screenshotRemoveDialog"
        title: qsTrId("files.shots.remove.title")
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
                text: qsTrId("files.shots.remove.confirmTitle").arg(root.pendingName)
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: qsTrId("files.shots.remove.body")
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "screenshotRemoveCancelButton"
                    text: qsTrId("files.common.cancel")
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "screenshotRemoveConfirmButton"
                    text: qsTrId("files.shots.remove.confirm")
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