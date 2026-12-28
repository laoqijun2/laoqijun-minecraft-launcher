// 实例备注分区：读取并保存实例自己的备注（经 instances.updateInstance 写入本机实例索引）。
// 备注只保存在本机，不随整合包导出、不写入游戏目录；切换分区或关闭窗口时自动保存未保存的修改。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-notes"

    property string savedText: ""
    property bool dirty: false
    property bool busy: false
    property string notice: ""
    property string errorText: ""

    function sync() {
        if (!root.controller || root.instanceId.length === 0)
            return
        if (root.dirty || root.busy)
            return
        var details = root.controller.instanceDetails(root.instanceId)
        var notes = (details && details.notes !== undefined && details.notes !== null) ? String(details.notes) : ""
        root.savedText = notes
        if (notesArea)
            notesArea.text = notes
        root.dirty = false
    }

    function save() {
        if (!root.controller || root.instanceId.length === 0)
            return false
        if (root.busy)
            return false
        var text = notesArea ? notesArea.text : root.savedText
        if (!root.dirty && text === root.savedText) {
            root.notice = "备注没有改动"
            root.errorText = ""
            return true
        }
        root.busy = true
        var ok = root.controller.updateInstance(root.instanceId, { "notes": text })
        var failure = ok ? "" : root.controllerError("保存备注失败")
        root.busy = false
        if (ok) {
            root.savedText = text
            root.dirty = false
            root.errorText = ""
            root.notice = "备注已保存（仅保存在本机）"
            return true
        }
        root.errorText = failure
        root.notice = ""
        return false
    }

    onInstanceIdChanged: root.sync()
    Component.onCompleted: root.sync()
    Component.onDestruction: {
        // 切换分区或关闭窗口时自动保存尚未保存的备注，避免输入丢失。
        if (root.dirty && !root.busy && root.controller && typeof root.controller.updateInstance === "function")
            root.controller.updateInstance(root.instanceId, { "notes": notesArea ? notesArea.text : root.savedText })
    }

    Connections {
        target: root.controller
        enabled: root.controller !== null
        function onInstancesChanged() { root.sync() }
    }

    Shortcut {
        sequences: ["Ctrl+S"]
        onActivated: root.save()
    }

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
                text: "备注"
            }
            QQC2.Label {
                objectName: "notesDirtyLabel"
                font: Kirigami.Theme.smallFont
                color: root.dirty ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.positiveTextColor
                text: root.busy ? "正在保存…" : (root.dirty ? "有未保存的修改" : "已保存")
            }
            QQC2.Button {
                objectName: "notesSaveButton"
                text: "保存备注"
                icon.name: "document-save"
                highlighted: root.dirty
                enabled: !root.busy
                onClicked: root.save()
            }
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            text: "备注只保存在本机（实例索引），用于记录这一套环境的玩法、注意事项或待办；不会写入游戏目录，也不随 LQJ 整合包导出。按 Ctrl+S 保存。"
        }

        QQC2.ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            contentHeight: notesArea.implicitHeight

            QQC2.TextArea {
                id: notesArea
                objectName: "notesTextArea"
                placeholderText: "写下这个实例的备注…"
                wrapMode: TextEdit.WrapAnywhere
                color: Kirigami.Theme.textColor
                selectionColor: Kirigami.Theme.highlightColor
                selectedTextColor: Kirigami.Theme.highlightedTextColor
                leftPadding: Kirigami.Units.smallSpacing * 2
                rightPadding: Kirigami.Units.smallSpacing * 2
                topPadding: Kirigami.Units.smallSpacing * 2
                bottomPadding: Kirigami.Units.smallSpacing * 2
                background: Rectangle {
                    color: Kirigami.Theme.backgroundColor
                    border.width: 1
                    border.color: Kirigami.Theme.alternateBackgroundColor
                    radius: Kirigami.Units.smallSpacing
                }
                onTextChanged: root.dirty = text !== root.savedText
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                objectName: "notesStatusLabel"
                Layout.fillWidth: true
                wrapMode: Text.WrapAnywhere
                font: Kirigami.Theme.smallFont
                color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                text: root.errorText.length > 0 ? root.errorText : root.notice
            }
            QQC2.Label {
                font: Kirigami.Theme.smallFont
                color: Kirigami.Theme.neutralTextColor
                text: notesArea ? notesArea.length + " 字" : ""
            }
        }
    }
}
