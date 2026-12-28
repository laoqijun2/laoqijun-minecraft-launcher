pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

// 安装前确认对话框（HMCL 式安装清单确认）：内容全部来自 DownloadController 的
// confirmation / installGroups / installSummary，QML 只展示；「开始安装」调用 install() 后
// 发出 installRequested()，由 DownloadPage 打开安装进度对话框。取消则回到版本详情。
QQC2.Dialog {
    id: root

    // 由 DownloadPage 注入 DownloadController；为 null 时按钮不生效。
    property var controller: null
    property string errorText: ""

    objectName: "installConfirmDialog"
    title: "确认安装"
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

    function start() {
        if (!root.controller)
            return
        if (root.controller.install()) {
            root.close()
            root.installRequested()
        } else {
            root.errorText = root.controller.installBlockedReason !== ""
                           ? root.controller.installBlockedReason
                           : "当前无法开始安装，请检查安装清单与下载源。"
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
                    text: "下载源：" + root.textOf("sourceModeName", "—")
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
                    text: "游戏目录（安装位置）：" + root.textOf("gameRoot", "—")
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: "加载器：" + root.textOf("loaderText", "无（只安装原版）")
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
                    text: root.info.optiFineEnabled
                          ? ("OptiFine：" + root.textOf("optiFineDisplay", "—")
                             + (root.textOf("optiFineCompatibilityLabel", "") !== ""
                                ? "（" + root.textOf("optiFineCompatibilityLabel", "") + "）" : "")
                             + (root.textOf("optiFinePackageText", "") !== ""
                                ? "\n安装包：" + root.textOf("optiFinePackageText", "") : ""))
                          : "OptiFine：不安装"
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: "Java：" + root.textOf("javaText", "—")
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
                        text: "预计下载 " + root.textOf("expectedDownloadText", "0 B")
                              + " · 已可复用 " + root.textOf("reusableText", "0 B")
                              + (root.info.unknownItems > 0
                                 ? " · " + root.info.unknownItems + " 项大小未知" : "")
                    }
                }

                // 内容分组摘要
                QQC2.Label {
                    Layout.fillWidth: true
                    text: "内容分组"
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
            text: "取消"
            onClicked: root.close()
        }
        QQC2.Button {
            objectName: "confirmInstallButton"
            text: "开始安装"
            highlighted: true
            enabled: root.controller !== null && root.controller.installReady
            onClicked: root.start()
        }
    }
}
