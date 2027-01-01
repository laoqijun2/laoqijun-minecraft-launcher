import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

QQC2.Dialog {
    id: dialog
    objectName: "gameDirectoryDialog"
    readonly property var directory: typeof gameDirectory !== "undefined" ? gameDirectory : null
    readonly property bool busy: directory !== null && directory.busy
    readonly property bool legacy: directory !== null && directory.needsMigration

    parent: QQC2.Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: busy ? QQC2.Popup.NoAutoClose : QQC2.Popup.CloseOnEscape
    width: Math.min(Kirigami.Units.gridUnit * 32, parent ? parent.width - 4 * Kirigami.Units.gridUnit : implicitWidth)
    height: Math.min(implicitHeight, parent ? parent.height - 3 * Kirigami.Units.gridUnit : implicitHeight)
    padding: Kirigami.Units.largeSpacing
    header: null

    onAboutToShow: if (dialog.directory) targetPath.text = dialog.directory.path
    Connections {
        target: dialog.directory
        function onDirectoryChanged() { dialog.close() }
    }
    // 目录选择器按需加载：仅点「浏览…」时创建，关闭后卸载（释放 FolderListModel 等），
    // 不在首帧或打开对话框时占用资源。选中只回填目标路径，仍须玩家点「确认并归并」。
    function openPicker() {
        if (pickerLoader.item && pickerLoader.item.opened)
            return
        pickerLoader.active = true
    }
    Loader {
        id: pickerLoader
        objectName: "gameDirectoryPickerLoader"
        active: false
        source: "FolderPicker.qml"
        onLoaded: {
            item.title = Qt.binding(function() { return qsTrId("home.gameDir.picker.title") })
            item.initialPath = targetPath.text.trim().length > 0 ? targetPath.text
                                : (dialog.directory ? dialog.directory.defaultPath : "")
            item.directoryChosen.connect(function(path) {
                targetPath.text = path
            })
            item.open()
        }
        Connections {
            target: pickerLoader.item
            enabled: pickerLoader.item !== null
            function onClosed() { pickerLoader.active = false }
        }
    }

    contentItem: ColumnLayout {
        spacing: Kirigami.Units.largeSpacing
        Kirigami.Heading {
            Layout.fillWidth: true
            level: 2
            text: dialog.legacy ? qsTrId("home.gameDir.dialog.mergeTitle") : qsTrId("home.gameDir.dialog.changeTitle")
            wrapMode: Text.Wrap
        }
        QQC2.ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: body.implicitHeight
            clip: true
            contentWidth: availableWidth
            QQC2.ScrollBar.horizontal.policy: QQC2.ScrollBar.AlwaysOff
            ColumnLayout {
                id: body
                width: scroll.availableWidth
                spacing: Kirigami.Units.mediumSpacing
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: qsTrId("home.gameDir.dialog.currentLocation").arg(dialog.directory ? dialog.directory.path : "")
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: dialog.legacy
                        ? qsTrId("home.gameDir.dialog.mergeIntro")
                        : qsTrId("home.gameDir.dialog.changeIntro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    enabled: !dialog.busy
                    QQC2.TextField {
                        id: targetPath
                        objectName: "gameDirectoryTarget"
                        Layout.minimumWidth: 0
                        Layout.fillWidth: true
                        placeholderText: qsTrId("home.gameDir.dialog.pathPlaceholder")
                        Accessible.name: qsTrId("home.gameDir.dialog.targetA11y")
                        selectByMouse: true
                    }
                    QQC2.Button {
                        objectName: "gameDirectoryBrowseButton"
                        text: qsTrId("home.common.browse")
                        icon.name: "folder-open"
                        onClicked: dialog.openPicker()
                    }
                }
                QQC2.Button {
                    text: qsTrId("home.gameDir.dialog.defaultPath")
                    enabled: !dialog.busy
                    onClicked: targetPath.text = dialog.directory.defaultPath
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTrId("home.gameDir.dialog.mergeNote")
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTrId("home.gameDir.dialog.keepNote")
                }
                QQC2.Label {
                    id: problem
                    objectName: "gameDirectoryError"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    visible: text.length > 0
                    text: dialog.directory ? dialog.directory.error : ""
                    color: Kirigami.Theme.negativeTextColor
                    onTextChanged: if (text.length) Qt.callLater(function() {
                        const view = scroll.contentItem as Flickable
                        if (view) view.contentY = Math.max(0, body.implicitHeight - scroll.availableHeight)
                    })
                }
            }
        }
        QQC2.ProgressBar { Layout.fillWidth: true; visible: dialog.busy; indeterminate: visible }
        RowLayout {
            Layout.fillWidth: true
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: dialog.busy ? qsTrId("home.gameDir.dialog.busy") : ""
            }
            QQC2.Button {
                objectName: "cancelGameDirectory"
                enabled: !dialog.busy
                text: qsTrId("home.common.cancel")
                onClicked: dialog.reject()
            }
            QQC2.Button {
                objectName: "confirmGameDirectory"
                enabled: !!dialog.directory && !dialog.busy && targetPath.text.trim().length > 0
                         && (dialog.legacy || targetPath.text !== dialog.directory.path)
                text: qsTrId("home.gameDir.dialog.confirm")
                onClicked: dialog.directory.confirm(targetPath.text)
            }
        }
    }
}