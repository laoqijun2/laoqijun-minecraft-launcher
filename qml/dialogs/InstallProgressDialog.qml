pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

// 安装进度/结果对话框：阶段、进度条（含在途字节）、字节与文件计数、当前文件、来源统计、
// 取消/继续/重试/恢复与完成后的启动入口。进度只绑定 DownloadController 的属性（无轮询、无 QML 定时器）。
// 安装中关闭对话框不会取消安装；可再次用下载页的「查看安装进度」重新打开。
QQC2.Dialog {
    id: root

    // 由 DownloadPage 注入 DownloadController；为 null 时只显示空状态。
    property var controller: null
    property string errorText: ""
    // 等待玩家选择本地补件的暂停文件相对路径；为空表示文件选择器不是为补件打开。
    property string pendingPausePath: ""

    objectName: "installProgressDialog"
    modal: true
    parent: QQC2.Overlay.overlay
    anchors.centerIn: parent
    closePolicy: root.running
                 ? QQC2.Popup.CloseOnEscape
                 : (QQC2.Popup.CloseOnEscape | QQC2.Popup.CloseOnPressOutside)
    width: Math.min(Kirigami.Units.gridUnit * 36,
                    parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 36)
    header: null
    height: Math.min(implicitHeight,
                                      parent ? parent.height - Kirigami.Units.gridUnit * 3 : implicitHeight)
    padding: Kirigami.Units.largeSpacing

    signal launchRequested()

    readonly property string state: root.controller ? root.controller.installState : "idle"
    readonly property bool running: root.controller ? root.controller.installing : false
    readonly property string versionId: {
        if (!root.controller)
            return ""
        var id = root.controller.selectedVersionId
        if (!id && root.controller.installResult && root.controller.installResult.versionId)
            id = root.controller.installResult.versionId
        return id || ""
    }
    title: root.running
           ? (root.versionId !== "" ? qsTrId("download.progress.title.installing").arg(root.versionId) : qsTrId("download.progress.title.installingNoVersion"))
           : root.state === "succeeded"
             ? (root.versionId !== "" ? qsTrId("download.progress.title.succeeded").arg(root.versionId) : qsTrId("download.progress.title.succeededNoVersion"))
             : root.state === "cancelled"
               ? (root.versionId !== "" ? qsTrId("download.progress.title.cancelled").arg(root.versionId) : qsTrId("download.progress.title.cancelledNoVersion"))
               : root.state === "failed"
                 ? (root.versionId !== "" ? qsTrId("download.progress.title.failed").arg(root.versionId) : qsTrId("download.progress.title.failedNoVersion"))
                 : (root.versionId !== "" ? qsTrId("download.progress.title.installing").arg(root.versionId) : qsTrId("download.progress.title.installingNoVersion"))

    onOpened: root.errorText = ""
    onClosed: {
        // 安装中关闭对话框不取消安装：控制器继续在后台运行，下载页可重新打开查看进度。
        root.pendingPausePath = ""
    }

    function localPath(url) {
        var text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function retry() {
        if (!root.controller)
            return
        if (!root.controller.retryInstall()) {
            root.errorText = root.controller.installBlockedReason !== ""
                           ? root.controller.installBlockedReason
                           : qsTrId("download.progress.error.blocked")
        } else {
            root.errorText = ""
        }
    }

    contentItem: ColumnLayout {
        spacing: Kirigami.Units.largeSpacing

        Kirigami.Heading {
            objectName: "installProgressTitle"
            Layout.fillWidth: true
            level: 2
            text: root.title
            wrapMode: Text.Wrap
            color: Kirigami.Theme.textColor
        }

        QQC2.ScrollView {
            id: progressScroll
            objectName: "progressScroll"
            implicitHeight: body.implicitHeight
            rightPadding: QQC2.ScrollBar.vertical.implicitWidth + Kirigami.Units.smallSpacing
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            QQC2.ScrollBar.vertical.policy: QQC2.ScrollBar.AsNeeded

            ColumnLayout {
                id: body
                width: progressScroll.availableWidth
                spacing: Kirigami.Units.largeSpacing

                // ---- 进行中：阶段 / 进度条 / 字节与文件计数 / 当前文件 / 来源统计 ----
                ColumnLayout {
                    visible: root.running
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing

                    QQC2.Label {
                        objectName: "progressPhaseLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.progressPhase : ""
                    }
                    QQC2.ProgressBar {
                        objectName: "installProgressBar"
                        Layout.fillWidth: true
                        from: 0
                        to: 1
                        value: root.controller ? root.controller.progressValue : 0
                    }
                    QQC2.Label {
                        objectName: "progressTextLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.progressText : ""
                    }
                    QQC2.Label {
                        objectName: "progressCurrentFileLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.controller !== null && root.controller.progressCurrentFile !== ""
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.progressCurrentFile : ""
                    }
                    QQC2.Label {
                        objectName: "progressSourceSummaryLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.controller !== null && root.controller.progressSourceSummary !== ""
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.progressSourceSummary : ""
                    }
                    QQC2.Label {
                        objectName: "installStatusTextLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.installStatusText : ""
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: qsTrId("download.progress.backgroundHint")
                    }
                }

                // ---- 已取消：保留断点，可继续安装 ----
                ColumnLayout {
                    visible: root.state === "cancelled"
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        objectName: "progressCancelledMessage"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.bold: true
                        color: Kirigami.Theme.positiveTextColor
                        text: qsTrId("download.progress.cancelled")
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.installStatusText : ""
                    }
                }

                // ---- 失败：原因 + 恢复入口（重试 / 本地补件 / 仅该文件换源 / 仅元数据换源） ----
                ColumnLayout {
                    visible: root.state === "failed"
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing

                    QQC2.Label {
                        objectName: "installErrorLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.negativeTextColor
                        text: root.controller ? root.controller.installError : ""
                    }
                    QQC2.Label {
                        objectName: "installRecoveryActionsLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.controller !== null && root.controller.installRecoveryActions.length > 0
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.installRecoveryActions.join("\n") : ""
                    }
                    QQC2.Button {
                        objectName: "recoverMetadataInstallButton"
                        visible: root.controller !== null && root.controller.installGated
                        text: qsTrId("download.progress.recover.metadata")
                        onClicked: {
                            if (root.controller)
                                root.controller.recoverMetadataSource()
                        }
                    }

                    // 锁定来源缺项而暂停的文件：逐文件提供本地补件或仅该文件临时换源。
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.controller !== null && root.controller.pausedFiles.length > 0
                        font.bold: true
                        color: Kirigami.Theme.textColor
                        text: qsTrId("download.progress.paused.title")
                    }
                    Repeater {
                        model: root.controller ? root.controller.pausedFiles : []
                        delegate: Rectangle {
                            id: pausedCard
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: pausedColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                            radius: Kirigami.Units.cornerRadius
                            color: Kirigami.Theme.alternateBackgroundColor
                            ColumnLayout {
                                id: pausedColumn
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: Kirigami.Units.smallSpacing
                                spacing: Kirigami.Units.smallSpacing / 2
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: Kirigami.Theme.textColor
                                    font.bold: true
                                    text: pausedCard.modelData.label || pausedCard.modelData.relativePath || ""
                                }
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: Kirigami.Theme.negativeTextColor
                                    text: pausedCard.modelData.failure || ""
                                }
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    visible: (pausedCard.modelData.recoveryHint || "") !== ""
                                    color: Kirigami.Theme.textColor
                                    text: pausedCard.modelData.recoveryHint || ""
                                }
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    visible: pausedCard.modelData.hasLocalFile === true
                                    color: Kirigami.Theme.textColor
                                    text: qsTrId("download.progress.paused.localFile").arg(pausedCard.modelData.localFile || "")
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Kirigami.Units.smallSpacing
                                    QQC2.Button {
                                        objectName: "recoverLocalButton"
                                        text: qsTrId("download.progress.paused.chooseLocal")
                                        onClicked: {
                                            root.pendingPausePath = pausedCard.modelData.relativePath || ""
                                            localFileDialog.open()
                                        }
                                    }
                                    QQC2.Button {
                                        objectName: "recoverOtherSourceButton"
                                        text: qsTrId("download.progress.paused.otherSource")
                                        enabled: pausedCard.modelData.allowOtherSource === true
                                        onClicked: {
                                            if (root.controller && pausedCard.modelData.relativePath)
                                                root.controller.recoverOtherSource(pausedCard.modelData.relativePath)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ---- 完成：结果摘要 ----
                ColumnLayout {
                    visible: root.state === "succeeded"
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        objectName: "installSuccessLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.bold: true
                        color: Kirigami.Theme.positiveTextColor
                        text: qsTrId("download.progress.succeeded")
                    }
                    QQC2.Label {
                        objectName: "installSummaryTextLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.installSummaryText : ""
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.controller !== null && root.controller.installNotes.length > 0
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.installNotes.join("\n") : ""
                    }
                }

                // ---- 尚未开始（直接打开对话框）：说明当前状态 ----
                QQC2.Label {
                    visible: !root.running && root.state === "idle"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: root.controller ? root.controller.installStatusText : qsTrId("download.progress.idle")
                }

                QQC2.Label {
                    objectName: "progressErrorLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: root.errorText !== ""
                    color: Kirigami.Theme.negativeTextColor
                    text: root.errorText
                }
            }
        }
    }

    footer: RowLayout {
        spacing: Kirigami.Units.smallSpacing
        Item { Layout.fillWidth: true }

        QQC2.Button {
            objectName: "cancelInstallButton"
            visible: root.running
            text: root.controller && root.controller.cancelling ? qsTrId("download.progress.cancelling") : qsTrId("download.progress.cancelInstall")
            onClicked: {
                if (root.controller)
                    root.controller.cancel()
            }
        }
        QQC2.Button {
            objectName: "closeProgressButton"
            visible: !root.running
            text: qsTrId("download.progress.close")
            onClicked: root.close()
        }
        QQC2.Button {
            objectName: "retryInstallButton"
            visible: root.state === "cancelled" || root.state === "failed"
            text: root.state === "cancelled" ? qsTrId("download.progress.continueInstall") : qsTrId("download.progress.retryInstall")
            highlighted: true
            enabled: root.controller !== null && root.controller.installReady
            onClicked: root.retry()
        }
        QQC2.Button {
            objectName: "launchGameButton"
            visible: root.state === "succeeded"
            text: qsTrId("download.progress.launch")
            highlighted: true
            onClicked: {
                root.close()
                root.launchRequested()
            }
        }
    }

    // 为暂停文件选择经校验的本地补件（本地文件路径由 FileDialog 选择后交给控制器校验）。
    FileDialog {
        id: localFileDialog
        title: qsTrId("download.progress.localFile.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        onAccepted: {
            var target = root.pendingPausePath
            root.pendingPausePath = ""
            if (root.controller && target !== "")
                root.controller.recoverLocalFile(target, root.localPath(selectedFile))
        }
        onRejected: root.pendingPausePath = ""
    }
}
