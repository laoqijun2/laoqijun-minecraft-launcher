// 关闭确认对话框：独立组件，只依赖 AppController 的公开属性与调用入口，由 Main.qml 挂载。
import QtQuick
import QtQuick.Controls as QQC2
import QtQuick.Layouts
import org.kde.kirigami as Kirigami

QQC2.Dialog {
    id: root

    // 由外壳注入 AppController；为 null 时对话框保持隐藏且按钮为空操作。
    property var controller: null

    objectName: "quitConfirmDialog"
    title: qsTrId("home.quit.title")
    modal: true
    anchors.centerIn: QQC2.Overlay.overlay
    closePolicy: QQC2.Popup.CloseOnEscape
    width: Math.min(Kirigami.Units.gridUnit * 30,
                    parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 30)
    padding: Kirigami.Units.largeSpacing
    // 对话框显示与否绑定 AppController；退出确认/取消都会改回 false。
    visible: root.controller ? root.controller.quitDialogVisible : false

    onClosed: {
        // Esc 或外部关闭视为取消：把控制器状态同步为不可见，避免下次 requestClose 不弹窗。
        if (root.controller && root.controller.quitDialogVisible)
            root.controller.cancelClose()
    }

    contentItem: ColumnLayout {
        spacing: Kirigami.Units.largeSpacing

        QQC2.Label {
            objectName: "quitDescriptionLabel"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.textColor
            // 说明文案由 AppController 提供：空闲/在途任务/游戏运行中分别说明。
            text: root.controller ? root.controller.quitDescription : qsTrId("home.quit.fallback")
        }
    }

    footer: RowLayout {
        spacing: Kirigami.Units.smallSpacing

        Item { Layout.fillWidth: true }

        QQC2.Button {
            id: cancelButton
            objectName: "quitCancelButton"
            text: qsTrId("home.common.cancel")
            focus: true
            onClicked: {
                if (root.controller)
                    root.controller.cancelClose()
            }
        }

        QQC2.Button {
            id: confirmButton
            objectName: "quitConfirmButton"
            text: qsTrId("home.quit.confirm")
            // destructive 语义：使用主题的负向色（不写死颜色值），退出按钮与普通按钮明显区分。
            background: Rectangle {
                implicitWidth: Kirigami.Units.gridUnit * 9
                implicitHeight: Kirigami.Units.gridUnit * 2
                radius: Kirigami.Units.cornerRadius
                color: confirmButton.down
                       ? Kirigami.Theme.negativeTextColor
                       : confirmButton.hovered
                         ? Qt.darker(Kirigami.Theme.negativeBackgroundColor, 1.15)
                         : Kirigami.Theme.negativeBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.negativeTextColor
            }
            contentItem: QQC2.Label {
                text: confirmButton.text
                color: confirmButton.down
                       ? Kirigami.Theme.negativeBackgroundColor
                       : Kirigami.Theme.negativeTextColor
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }
            onClicked: {
                if (root.controller)
                    root.controller.confirmClose()
            }
        }
    }
}
