// 首页：当前实例与就绪状态、启动/取消与失败诊断、游戏目录与 Java、问题与诊断、窗口行为提示、快捷入口。
// 只绑定 InstancesController 的公开属性并调用 Q_INVOKABLE；上下文属性用 typeof 守卫，便于独立测试。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../dialogs"

Kirigami.ScrollablePage {
    id: page
    objectName: "page-home"
    title: "首页"

    property var controller: (typeof instances !== "undefined" ? instances : null)
    property var appController: (typeof app !== "undefined" ? app : null)
    property var accountsController: (typeof accounts !== "undefined" ? accounts : null)
    property bool issuesExpanded: false
    property bool diagnosticsExpanded: false
    property bool logExpanded: false

    function navigate(target) {
        if (page.appController && typeof page.appController.navigate === "function")
            page.appController.navigate(target)
    }

    function badgeColor(level) {
        if (level === 1) return Kirigami.Theme.positiveTextColor
        if (level === 2) return Kirigami.Theme.negativeTextColor
        if (level === 3) return Kirigami.Theme.negativeTextColor
        return Kirigami.Theme.neutralTextColor
    }

    // 导入对话框按需创建（首次打开才实例化，避免首帧构造整组文件选择/列表控件，降低启动耗时与空闲占用）。
    function prepareImportDialog(dialog) {
        if (dialog.controller) {
            dialog.controller.reset()
            if (page.controller) {
                var source = page.controller.currentInstanceVersionDirectory
                if (!source)
                    source = page.controller.gamePath
                if (source)
                    dialog.controller.sourcePath = source
            }
        }
    }
    function openImportDialog() {
        if (importLoader.item) {
            page.prepareImportDialog(importLoader.item)
            importLoader.item.open()
        } else {
            importLoader.active = true
        }
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Kirigami.Units.largeSpacing
        anchors.rightMargin: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // ---- 顶部状态卡：当前实例、就绪徽标、摘要、身份、检查 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 2
                        text: "当前实例"
                        color: Kirigami.Theme.textColor
                    }
                    Rectangle {
                        radius: Kirigami.Units.smallSpacing
                        color: Kirigami.Theme.alternateBackgroundColor
                        border.width: 1
                        border.color: page.badgeColor(page.controller ? page.controller.badgeLevel : 0)
                        implicitWidth: badgeLabel.implicitWidth + Kirigami.Units.largeSpacing
                        implicitHeight: badgeLabel.implicitHeight + Kirigami.Units.smallSpacing
                        QQC2.Label {
                            id: badgeLabel
                            objectName: "homeBadge"
                            anchors.centerIn: parent
                            text: page.controller ? page.controller.badgeText : "等待检查"
                            color: page.badgeColor(page.controller ? page.controller.badgeLevel : 0)
                            font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.controller ? page.controller.hasInstances : false
                    QQC2.Label { text: "游戏实例" }
                    QQC2.ComboBox {
                        id: instanceCombo
                        objectName: "homeInstanceCombo"
                        Layout.fillWidth: true
                        model: page.controller ? page.controller.model : null
                        textRole: "name"
                        currentIndex: page.controller ? page.controller.currentInstanceIndex : -1
                        onActivated: {
                            if (!page.controller)
                                return
                            var id = page.controller.instanceIdAt(instanceCombo.currentIndex)
                            if (id.length > 0)
                                page.controller.selectInstance(id)
                        }
                    }
                }

                QQC2.Label {
                    objectName: "homeEmptyState"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: page.controller ? !page.controller.hasInstances : true
                    color: Kirigami.Theme.neutralTextColor
                    text: "还没有游戏实例。完成文件检查后启动会自动为当前版本建立默认实例；也可以去下载版本或导入本地游戏。"
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller ? page.controller.reportSummary : ""
                    objectName: "homeReportSummary"
                }

                QQC2.Label {
                    objectName: "homeStatusText"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: page.controller ? page.controller.statusText : ""
                }

                QQC2.Label {
                    objectName: "homeIdentity"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "当前身份：" + (page.accountsController && page.accountsController.currentAccountName
                                                ? page.accountsController.currentAccountName
                                                : (page.controller ? page.controller.identitySummary : "—"))
                }

                QQC2.Label {
                    objectName: "homeLatestRelease"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller
                          ? (page.controller.latestRelease.length > 0
                             ? "最新正式版：" + page.controller.latestRelease
                               + (page.controller.latestSnapshot.length > 0 ? " · 最新快照：" + page.controller.latestSnapshot : "")
                             : (page.controller.versionsError.length > 0 ? page.controller.versionsError : ""))
                          : ""
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.BusyIndicator {
                        running: page.controller ? page.controller.checking : false
                        visible: running
                        implicitWidth: Kirigami.Units.gridUnit
                        implicitHeight: Kirigami.Units.gridUnit
                    }
                    QQC2.Button {
                        objectName: "checkButton"
                        text: page.controller && page.controller.checking ? "取消检查" : "检查"
                        icon.name: page.controller && page.controller.checking ? "process-stop" : "view-refresh"
                        enabled: page.controller ? (page.controller.checking || page.controller.canCheck) : false
                        onClicked: {
                            if (!page.controller)
                                return
                            if (page.controller.checking)
                                page.controller.cancelCheck()
                            else
                                page.controller.startCheck()
                        }
                    }
                    QQC2.Button {
                        objectName: "openInstancesButton"
                        text: "管理实例"
                        icon.name: "view-list-details"
                        onClicked: page.navigate("instances")
                    }
                    Item { Layout.fillWidth: true }
                }

                // 目录里有多个版本时由玩家明确选择，不擅自挑一个。
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.controller ? page.controller.versionChoices.length > 0 : false
                    QQC2.Label { text: "此目录中有多个版本：" }
                    Repeater {
                        model: page.controller ? page.controller.versionChoices : []
                        delegate: QQC2.Button {
                            required property string modelData
                            required property int index
                            text: modelData.split("/").pop()
                            onClicked: {
                                if (page.controller)
                                    page.controller.chooseVersion(page.controller.versionChoiceAt(index))
                            }
                        }
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }

        // ---- 启动卡：启动/取消、阶段文案、失败原因与恢复建议 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "launchButton"
                        highlighted: true
                        enabled: page.controller
                                 ? ((page.controller.launchState === "preparing" || page.controller.launchState === "running")
                                    ? true : page.controller.canLaunch)
                                 : false
                        icon.name: page.controller && (page.controller.launchState === "preparing" || page.controller.launchState === "running")
                                   ? "process-stop" : "media-playback-start"
                        text: page.controller && (page.controller.launchState === "preparing" || page.controller.launchState === "running")
                              ? "取消启动" : "启动游戏"
                        onClicked: {
                            if (!page.controller)
                                return
                            if (page.controller.launchState === "preparing" || page.controller.launchState === "running")
                                page.controller.cancelLaunch()
                            else
                                page.controller.launch()
                        }
                    }
                    QQC2.BusyIndicator {
                        running: page.controller ? (page.controller.launchState === "preparing") : false
                        visible: running
                        implicitWidth: Kirigami.Units.gridUnit
                        implicitHeight: Kirigami.Units.gridUnit
                    }
                    QQC2.Label {
                        objectName: "launchPhaseText"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        visible: text.length > 0
                        text: page.controller ? page.controller.launchPhaseText : ""
                    }
                }

                QQC2.Label {
                    objectName: "launchDetail"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller ? page.controller.launchDetail : ""
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: page.controller ? (!page.controller.ready && !page.controller.checking && page.controller.launchState !== "failed") : false
                    color: Kirigami.Theme.neutralTextColor
                    text: "请先点「检查」确认本地文件与 Java 就绪；有未处理的问题时不能启动。"
                }

                // 启动失败：原因、恢复建议、可展开日志片段与复制诊断。
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.controller ? page.controller.launchState === "failed" : false

                    QQC2.Label {
                        objectName: "launchFailureReason"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.negativeTextColor
                        text: page.controller ? ("原因：" + page.controller.launchFailureReason) : ""
                    }
                    QQC2.Label {
                        objectName: "launchSuggestion"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: page.controller ? ("恢复建议：" + page.controller.launchSuggestion) : ""
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "launchLogToggleButton"
                            text: page.logExpanded ? "收起日志片段" : "展开日志片段"
                            visible: page.controller ? page.controller.launchLogExcerpt.length > 0 : false
                            onClicked: page.logExpanded = !page.logExpanded
                        }
                        QQC2.Button {
                            objectName: "copyLaunchDiagnosticsButton"
                            text: "复制诊断"
                            icon.name: "edit-copy"
                            onClicked: {
                                if (page.controller)
                                    page.controller.copyDiagnosticsToClipboard()
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }
                    QQC2.Label {
                        objectName: "launchLogExcerpt"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        visible: page.logExpanded && text.length > 0
                        color: Kirigami.Theme.neutralTextColor
                        text: page.controller ? page.controller.launchLogExcerpt : ""
                    }
                }
            }
        }

        // ---- 实例与路径卡：游戏目录、Java、检查到的版本/加载器/Java 信息 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 3
                    text: "游戏目录与 Java"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "选择游戏根目录或 versions 下的版本文件夹，以及 Java 可执行文件或安装目录；Java 留空时自动检测系统 Java。"
                }

                QQC2.Label { text: "游戏目录" }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: gamePathField
                        objectName: "gamePathField"
                        Layout.fillWidth: true
                        placeholderText: "选择游戏根目录或 versions 下的版本文件夹"
                        text: page.controller ? page.controller.gamePath : ""
                        enabled: page.controller ? !page.controller.checkLocked : false
                        onTextEdited: {
                            if (page.controller)
                                page.controller.gamePath = text
                        }
                        onAccepted: {
                            if (page.controller && !page.controller.checking)
                                page.controller.startCheck()
                        }
                    }
                    QQC2.Button {
                        objectName: "browseGameButton"
                        text: "选择目录"
                        icon.name: "folder-open"
                        enabled: page.controller ? !page.controller.checkLocked : false
                        onClicked: gameFolderDialog.open()
                    }
                }

                QQC2.Label { text: "Java 运行时" }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: javaPathField
                        objectName: "javaPathField"
                        Layout.fillWidth: true
                        placeholderText: "留空则自动检测系统 Java；可填可执行文件或安装目录"
                        text: page.controller ? page.controller.javaPath : ""
                        enabled: page.controller ? !page.controller.checkLocked : false
                        onTextEdited: {
                            if (page.controller)
                                page.controller.javaPath = text
                        }
                        onAccepted: {
                            if (page.controller && !page.controller.checking)
                                page.controller.startCheck()
                        }
                    }
                    QQC2.Button {
                        objectName: "browseJavaButton"
                        text: "选择 Java"
                        icon.name: "application-x-executable"
                        enabled: page.controller ? !page.controller.checkLocked : false
                        onClicked: javaFileDialog.open()
                    }
                }

                QQC2.Label {
                    objectName: "homeVersionInfo"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: page.controller && page.controller.reportVersion.length > 0
                          ? "版本：" + page.controller.reportVersion + " · 加载器：" + page.controller.reportLoaderText
                          : "版本：尚未检查"
                }
                QQC2.Label {
                    objectName: "homeJavaInfo"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: "Java：" + (page.controller && page.controller.reportJavaText.length > 0
                                       ? page.controller.reportJavaText : "尚未检查")
                }
                QQC2.Label {
                    objectName: "homeInstanceJava"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    visible: text.length > 0
                    text: page.controller ? page.controller.currentInstanceJavaText : ""
                    QQC2.ToolTip.visible: instanceJavaHover.hovered && text.length > 0
                    QQC2.ToolTip.text: page.controller ? page.controller.currentInstanceJavaTip : ""
                    HoverHandler { id: instanceJavaHover }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "openInstanceFolderButton"
                        text: "打开实例目录"
                        icon.name: "folder-open"
                        enabled: page.controller ? page.controller.currentInstanceId.length > 0 : false
                        onClicked: {
                            if (page.controller)
                                page.controller.openInstanceFolder()
                        }
                    }
                    QQC2.Button {
                        objectName: "homeManageInstancesButton"
                        text: "管理实例"
                        icon.name: "view-list-details"
                        onClicked: page.navigate("instances")
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }

        // ---- 问题与诊断卡：issues 逐条、脱敏诊断文本（可折叠）、复制诊断、窗口策略提示 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 3
                        text: "问题与诊断"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Button {
                        objectName: "issuesToggleButton"
                        text: page.issuesExpanded ? "收起检查详情" : "展开检查详情"
                        visible: page.controller ? page.controller.hasIssues : false
                        onClicked: page.issuesExpanded = !page.issuesExpanded
                    }
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: page.controller ? (!page.controller.hasIssues) : true
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller && page.controller.issues.length === 0 && page.controller.ready
                          ? "当前没有待处理的问题。"
                          : "检查或启动后，待处理的问题会列在这里。"
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.issuesExpanded && (page.controller ? page.controller.hasIssues : false)
                    Repeater {
                        model: page.controller ? page.controller.issues : []
                        delegate: QQC2.Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.textColor
                            text: "· " + modelData
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "diagnosticsToggleButton"
                        text: page.diagnosticsExpanded ? "收起诊断文本" : "展开诊断文本"
                        onClicked: page.diagnosticsExpanded = !page.diagnosticsExpanded
                    }
                    QQC2.Button {
                        objectName: "copyDiagnosticsButton"
                        text: "复制诊断"
                        icon.name: "edit-copy"
                        onClicked: {
                            if (page.controller)
                                page.controller.copyDiagnosticsToClipboard()
                        }
                    }
                    Item { Layout.fillWidth: true }
                }

                QQC2.TextArea {
                    id: diagnosticsArea
                    objectName: "diagnosticsText"
                    Layout.fillWidth: true
                    Layout.maximumHeight: Kirigami.Units.gridUnit * 14
                    visible: page.diagnosticsExpanded
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    text: page.controller ? page.controller.diagnosticsText : ""
                }

                QQC2.Label {
                    objectName: "diagnosticsCopyStatus"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.positiveTextColor
                    text: page.controller ? page.controller.diagnosticsCopyStatus : ""
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "诊断文本与复制内容都经过脱敏，不显示、不复制访问令牌、刷新令牌或登录凭据。"
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        objectName: "windowPolicyText"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: "窗口行为：" + (page.controller ? page.controller.windowPreferenceText : "—")
                    }
                    QQC2.Button {
                        objectName: "windowSettingsButton"
                        text: "去设置"
                        icon.name: "configure"
                        onClicked: page.navigate("settings")
                    }
                }
                QQC2.Label {
                    objectName: "windowPreferenceHintText"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller ? page.controller.windowPreferenceHint : ""
                }
            }
        }

        // ---- 快捷入口 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 3
                    text: "快捷入口"
                    color: Kirigami.Theme.textColor
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "openDownloadButton"
                        text: "下载版本"
                        icon.name: "download"
                        onClicked: page.navigate("download")
                    }
                    QQC2.Button {
                        objectName: "openModsButton"
                        text: "添加模组"
                        icon.name: "plugins"
                        onClicked: page.navigate("mods")
                    }
                    QQC2.Button {
                        objectName: "openImportButton"
                        text: "导入本地游戏"
                        icon.name: "document-import"
                        onClicked: page.openImportDialog()
                    }
                    QQC2.Button {
                        objectName: "openAccountsButton"
                        text: "账号"
                        icon.name: "user-identity"
                        onClicked: page.navigate("accounts")
                    }
                    QQC2.Button {
                        objectName: "openSettingsButton"
                        text: "设置"
                        icon.name: "configure"
                        onClicked: page.navigate("settings")
                    }
                }
            }
        }
    }

    // 游戏目录 / Java 选择：使用 QtQuick.Dialogs（不用 Qt.labs.platform）。
    FolderDialog {
        id: gameFolderDialog
        title: "选择游戏根目录或版本文件夹"
        onAccepted: {
            if (!page.controller)
                return
            page.controller.gamePath = decodeURIComponent(selectedFolder.toString().replace(/^file:\/\//, ""))
        }
    }
    FileDialog {
        id: javaFileDialog
        title: "选择 Java 可执行文件"
        nameFilters: ["Java 可执行文件 (*)", "所有文件 (*)"]
        onAccepted: {
            if (!page.controller)
                return
            page.controller.javaPath = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
        }
    }

    // 字段与控制器双向同步：玩家输入后绑定会被打断，选择实例等外部改动经这里回填。
    Connections {
        target: page.controller
        function onGamePathChanged() {
            if (page.controller && gamePathField.text !== page.controller.gamePath)
                gamePathField.text = page.controller.gamePath
        }
        function onJavaPathChanged() {
            if (page.controller && javaPathField.text !== page.controller.javaPath)
                javaPathField.text = page.controller.javaPath
        }
        function onCurrentInstanceChanged() {
            if (page.controller)
                instanceCombo.currentIndex = page.controller.currentInstanceIndex
        }
    }

    Loader {
        id: importLoader
        objectName: "importDialogLoader"
        active: false
        source: "../dialogs/ImportDialog.qml"
        onLoaded: {
            page.prepareImportDialog(item)
            item.open()
        }
    }

    Component.onCompleted: {
        if (page.controller && typeof page.controller.refreshVersions === "function")
            page.controller.refreshVersions()
    }
}
