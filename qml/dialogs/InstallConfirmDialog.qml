pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

// 安装前确认对话框（HMCL 式安装清单确认）：内容全部来自 DownloadController 的
// confirmation / installGroups / installSummary，QML 只展示；「开始安装」调用 install() 后
// 发出 installRequested()，由 DownloadPage 打开安装进度对话框。取消则回到版本详情。
QQC2.Dialog {
    id: root

    // 由 DownloadPage 注入 DownloadController；为 null 时按钮不生效。
    property var controller: null
    property string errorText: ""

    objectName: "installConfirmDialog"
    title: qsTrId("download.confirm.title")
    modal: true
    parent: QQC2.Overlay.overlay
    anchors.centerIn: parent
    closePolicy: QQC2.Popup.CloseOnEscape
    width: Math.min(Kirigami.Units.gridUnit * 36,
                    parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 36)
    header: null
    height: Math.min(implicitHeight,
                                      parent ? parent.height - Kirigami.Units.gridUnit * 3 : implicitHeight)
    padding: Kirigami.Units.largeSpacing

    signal installRequested()

    readonly property var info: root.controller ? root.controller.confirmation : ({})
    readonly property var groups: root.controller ? root.controller.installGroups : []

    onOpened: root.errorText = ""

    function textOf(key, fallback) {
        var value = root.info[key]
        return value === undefined || value === null || value === "" ? fallback : String(value)
    }

    // OptiFine 行：启用时显示版本、兼容标签与本地安装包；未启用时显示「不安装」。
    function optiFineText() {
        if (!root.info.optiFineEnabled)
            return qsTrId("download.confirm.optiFine.disabled")
        var display = root.textOf("optiFineDisplay", "—")
        var compat = root.textOf("optiFineCompatibilityLabel", "")
        var pkg = root.textOf("optiFinePackageText", "")
        if (compat !== "" && pkg !== "")
            return Format.formatArgs(qsTrId("download.confirm.optiFine.withCompatAndPackage"), [display, compat, pkg])
        if (compat !== "")
            return Format.formatArgs(qsTrId("download.confirm.optiFine.withCompat"), [display, compat])
        if (pkg !== "")
            return Format.formatArgs(qsTrId("download.confirm.optiFine.withPackage"), [display, pkg])
        return qsTrId("download.confirm.optiFine.plain").arg(display)
    }

    function start() {
        if (!root.controller)
            return
        if (root.controller.install()) {
            root.close()
            root.installRequested()
        } else {
            root.errorText = root.controller.installBlockedReason !== ""
                           ? root.controller.installBlockedReason
                           : qsTrId("download.confirm.error.blocked")
        }
    }

    contentItem: ColumnLayout {
        spacing: Kirigami.Units.largeSpacing

        Kirigami.Heading {
            objectName: "installConfirmTitle"
            Layout.fillWidth: true
            level: 2
            text: root.title
            wrapMode: Text.Wrap
            color: Kirigami.Theme.textColor
        }

        QQC2.ScrollView {
            id: confirmScroll
            objectName: "confirmScroll"
            implicitHeight: body.implicitHeight
            rightPadding: QQC2.ScrollBar.vertical.implicitWidth + Kirigami.Units.smallSpacing
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            QQC2.ScrollBar.vertical.policy: QQC2.ScrollBar.AsNeeded

            ColumnLayout {
                id: body
                width: confirmScroll.availableWidth
                spacing: Kirigami.Units.largeSpacing

                QQC2.Label {
                    objectName: "confirmVersionLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: root.textOf("versionText", "—")
                    font.bold: true
                    color: Kirigami.Theme.textColor
                }

                // 安装位置与来源策略
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: qsTrId("download.confirm.source").arg(root.textOf("sourceModeName", "—"))
                }
                QQC2.Label {
                    objectName: "confirmSourcePolicyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: root.textOf("sourcePolicyText", "")
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    objectName: "confirmGameRootLabel"
                    text: qsTrId("download.confirm.gameRoot").arg(root.textOf("gameRoot", "—"))
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: qsTrId("download.confirm.loader").arg(root.textOf("loaderText", qsTrId("download.confirm.loader.none")))
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    visible: root.textOf("loaderNote", "") !== ""
                    text: root.textOf("loaderNote", "")
                }
                QQC2.Label {
                    objectName: "confirmOptiFineLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: root.optiFineText()
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: qsTrId("download.confirm.java").arg(root.textOf("javaText", "—"))
                }

                // 预计下载与可复用汇总
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: confirmSummary.implicitHeight + Kirigami.Units.smallSpacing * 2
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.alternateBackgroundColor
                    QQC2.Label {
                        id: confirmSummary
                        objectName: "confirmSummaryLabel"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: Kirigami.Units.smallSpacing
                        anchors.rightMargin: Kirigami.Units.smallSpacing
                        wrapMode: Text.Wrap
                        font.bold: true
                        color: Kirigami.Theme.textColor
                        text: root.info.unknownItems > 0
                              ? Format.formatArgs(qsTrId("download.confirm.summary.withUnknown"), [root.textOf("expectedDownloadText", "0 B"), root.textOf("reusableText", "0 B"), root.info.unknownItems])
                              : Format.formatArgs(qsTrId("download.confirm.summary.base"), [root.textOf("expectedDownloadText", "0 B"), root.textOf("reusableText", "0 B")])
                    }
                }

                // 内容分组摘要
                QQC2.Label {
                    Layout.fillWidth: true
                    text: qsTrId("download.confirm.groups")
                    font.bold: true
                    color: Kirigami.Theme.textColor
                }
                Repeater {
                    model: root.groups
                    delegate: QQC2.Label {
                        required property var modelData
                        objectName: "confirmGroup_" + modelData.key
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: modelData.summaryText || ""
                    }
                }
            }
        }

        QQC2.Label {
            objectName: "confirmErrorLabel"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: root.errorText !== ""
            color: Kirigami.Theme.negativeTextColor
            text: root.errorText
        }
    }

    footer: RowLayout {
        spacing: Kirigami.Units.smallSpacing
        Item { Layout.fillWidth: true }
        QQC2.Button {
            objectName: "cancelInstallConfirmButton"
            text: qsTrId("download.common.cancel")
            onClicked: root.close()
        }
        QQC2.Button {
            objectName: "confirmInstallButton"
            text: qsTrId("download.confirm.start")
            highlighted: true
            enabled: root.controller !== null && root.controller.installReady
            onClicked: root.start()
        }
    }
}