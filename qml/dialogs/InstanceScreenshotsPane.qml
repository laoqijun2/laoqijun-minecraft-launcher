// 截图分区：以真实缩略图网格预览实例 screenshots/ 目录里的图片（png/jpg），
// 点击图片可放大预览，支持打开文件、打开截图目录、刷新与删除（二次确认）。
// 缩略图直接从本地文件读取（file:// URL），不上传；游戏运行中禁止删除。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-screenshots"

    property var shots: []
    property var previewShot: null
    property string notice: ""
    property string errorText: ""
    property string pendingPath: ""
    property string pendingName: ""

    function refresh() {
        root.errorText = ""
        root.notice = ""
        if (!root.files || root.instanceId.length === 0) {
            root.shots = []
            return
        }
        var list = root.files.screenshots(root.instanceId)
        if (root.files.lastError) {
            root.shots = []
            root.errorText = String(root.files.lastError)
            return
        }
        root.shots = list || []
    }

    function openDirectory() {
        if (!root.files) return
        if (!root.files.openFolder(root.instanceId, "screenshots"))
            root.errorText = root.fileError()
    }

    function openShot(entry) {
        if (!root.files || !entry) return
        if (!root.files.openPath(root.instanceId, entry.path))
            root.errorText = root.fileError()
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
        var failure = ok ? "" : root.fileError()
        root.pendingPath = ""
        root.pendingName = ""
        if (root.previewShot && root.previewShot.name === name) {
            root.previewShot = null
            previewDialog.close()
        }
        root.refresh()
        if (ok)
            root.notice = "已删除截图 " + name
        else
            root.errorText = failure.length > 0 ? failure : "删除截图失败"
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
                text: "截图（screenshots/）"
            }
            QQC2.Button {
                objectName: "screenshotOpenDirButton"
                text: "打开截图目录"
                icon.name: "folder-open"
                onClicked: root.openDirectory()
            }
            QQC2.Button {
                objectName: "screenshotRefreshButton"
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
            text: "这里直接读取本实例 screenshots/ 里的图片做预览（仅在本地显示，不上传）。点击图片放大查看；「打开」会用系统默认图片查看器打开文件。"
        }

        QQC2.Label {
            objectName: "screenshotRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: "游戏运行中：结束进程后才能删除截图，避免与游戏写入截图目录冲突。"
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
            text: "还没有截图。游戏里按 F2 截图后，图片会出现在本实例的 screenshots/ 目录，这里会自动列出预览。"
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
                            text: "无法预览"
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
                        text: (modelData.width > 0 ? modelData.width + "×" + modelData.height + " · " : "")
                              + root.formatSize(modelData.size) + " · " + root.formatTime(modelData.modifiedMs)
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "screenshotPreview-" + index
                            Layout.fillWidth: true
                            text: "放大"
                            onClicked: root.showPreview(modelData)
                        }
                        QQC2.Button {
                            objectName: "screenshotOpen-" + index
                            text: "打开"
                            onClicked: root.openShot(modelData)
                        }
                        QQC2.Button {
                            objectName: "screenshotDelete-" + index
                            text: "删除"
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
            text: root.errorText.length > 0 ? root.errorText : root.notice
        }
    }

    // 放大预览：真实读取原图；可打开文件或删除。
    QQC2.Dialog {
        id: previewDialog
        objectName: "screenshotPreviewDialog"
        title: root.previewShot ? String(root.previewShot.name || "截图预览") : "截图预览"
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
                text: root.previewShot
                      ? (String(root.previewShot.name || "") + " · "
                         + (root.previewShot.width > 0 ? root.previewShot.width + "×" + root.previewShot.height + " · " : "")
                         + root.formatSize(root.previewShot.size) + " · " + root.formatTime(root.previewShot.modifiedMs))
                      : ""
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                QQC2.Button {
                    objectName: "screenshotPreviewOpenButton"
                    text: "用默认程序打开"
                    icon.name: "document-open"
                    enabled: root.previewShot !== null
                    onClicked: if (root.previewShot) root.openShot(root.previewShot)
                }
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "screenshotPreviewCloseButton"
                    text: "关闭"
                    onClicked: previewDialog.close()
                }
            }
        }
    }

    QQC2.Dialog {
        id: removeDialog
        objectName: "screenshotRemoveDialog"
        title: "删除截图"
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
                text: "确定删除截图「" + root.pendingName + "」？"
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: "图片会从本实例的 screenshots/ 目录永久删除，无法恢复。"
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "screenshotRemoveCancelButton"
                    text: "取消"
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "screenshotRemoveConfirmButton"
                    text: "删除截图"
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
