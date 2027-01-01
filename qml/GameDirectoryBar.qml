import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

RowLayout {
    id: bar
    readonly property var directory: typeof gameDirectory !== "undefined" ? gameDirectory : null
    visible: directory !== null
    Layout.fillWidth: true
    spacing: Kirigami.Units.smallSpacing

    QQC2.Label {
        text: qsTrId("home.gameDir.label")
        font.bold: true
        color: Kirigami.Theme.textColor
    }
    QQC2.Label {
        id: pathLabel
        objectName: "managedGamePath"
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        elide: Text.ElideMiddle
        textFormat: Text.PlainText
        text: bar.directory ? bar.directory.path : ""
        color: Kirigami.Theme.textColor
        HoverHandler { id: hover }
        QQC2.ToolTip.visible: truncated && hover.hovered
        QQC2.ToolTip.text: pathLabel.text
    }
    QQC2.Button {
        objectName: "changeGameDirectory"
        icon.name: "folder-open"
        text: bar.directory && bar.directory.needsMigration ? qsTrId("home.gameDir.mergeLegacy") : qsTrId("home.gameDir.change")
        enabled: bar.directory !== null && !bar.directory.busy
        onClicked: bar.directory.requestChange()
    }
}
