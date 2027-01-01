// 首页：快速启动（当前实例、启动/停止、阶段与失败诊断）、游戏目录、账号与快捷入口。
// 手动检查与路径输入已移除：启动时按实例/全局检查设置自动核对，失败原因、恢复建议与诊断文本保留。
// 上下文属性（app/instances/accounts）用 typeof 守卫，便于独立测试。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../dialogs"
import ".." as Shared
import "../Format.js" as Format

Kirigami.ScrollablePage {
    id: page
    objectName: "page-home"
    title: qsTrId("home.nav.home")

    property var controller: (typeof instances !== "undefined" ? instances : null)
    property var appController: (typeof app !== "undefined" ? app : null)
    property var accountsController: (typeof accounts !== "undefined" ? accounts : null)
    // 操作失败提示保存“文案工厂 + 原始动态文本”，展示为只读绑定；切换界面语言后随重译自动刷新。
    property var actionSpec: null
    property string actionRaw: ""
    readonly property string actionMessage: page.actionRaw.length > 0 ? page.actionRaw : (page.actionSpec ? page.actionSpec() : "")

    function setActionMessage(spec, raw) {
        page.actionSpec = spec || null
        page.actionRaw = raw || ""
    }
    property bool diagnosticsExpanded: false
    property bool logExpanded: false

    // 独立加载/测试且主窗口未提供窗口管理时的回退信号。
    signal packImportRequested()
    signal newInstanceRequested()
    signal instanceManageRequested(string instanceId)

    readonly property string currentInstanceId: page.controller && page.controller.currentInstanceId
                                               ? page.controller.currentInstanceId : ""
    readonly property bool launchBusy: page.controller
                                       ? (page.controller.launchState === "preparing" || page.controller.launchState === "running")
                                       : false
    readonly property bool hasInstances: page.controller ? page.controller.hasInstances === true : false


    function navigate(target) {
        if (page.appController && typeof page.appController.navigate === "function")
            page.appController.navigate(target)
    }
    function openImportDialog() { importLoader.open() }
    // 整合包导入入口：交给主窗口打开新建窗口的「导入整合包」页签；独立加载时发信号或回退下载页。
    function openPackImport() {
        page.setActionMessage(null, "")
        var host = Window.window
        if (host && typeof host.openNewInstanceWindow === "function") {
            host.openNewInstanceWindow("pack")
            return
        }
        page.packImportRequested()
    }
    function openNewInstance() {
        page.setActionMessage(null, "")
        var host = Window.window
        if (host && typeof host.openNewInstanceWindow === "function") {
            host.openNewInstanceWindow("custom")
            return
        }
        page.newInstanceRequested()
    }
    function openInstanceManage() {
        page.setActionMessage(null, "")
        var host = Window.window
        if (page.currentInstanceId.length > 0 && host && typeof host.openInstanceWindow === "function") {
            host.openInstanceWindow(page.currentInstanceId)
            return
        }
        if (page.currentInstanceId.length > 0)
            page.instanceManageRequested(page.currentInstanceId)
        else
            page.navigate("instances")
    }
    function openInstanceFolder() {
        page.setActionMessage(null, "")
        if (!page.controller || page.currentInstanceId.length === 0)
            return
        if (!page.controller.openInstanceFolder(page.currentInstanceId))
            page.setActionMessage(page.controller.actionError ? null : function() { return qsTrId("home.common.openFolderFailed") },
                                  page.controller.actionError || "")
    }
    function launchOrStop() {
        page.setActionMessage(null, "")
        if (!page.controller)
            return
        if (page.launchBusy) {
            // 停止：优先按 id 停止正在运行的实例；准备阶段仍用取消启动。
            if (typeof page.controller.stopInstance === "function"
                    && page.controller.runningInstanceId && page.controller.runningInstanceId.length > 0)
                page.controller.stopInstance(page.controller.runningInstanceId)
            else
                page.controller.cancelLaunch()
            return
        }
        var ok = false
        if (typeof page.controller.launchInstance === "function" && page.currentInstanceId.length > 0)
            ok = page.controller.launchInstance(page.currentInstanceId)
        else
            ok = page.controller.launch()
        if (!ok)
            page.setActionMessage(page.controller.actionError ? null : function() { return qsTrId("home.common.launchFailed") },
                                  page.controller.actionError || "")
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Kirigami.Units.largeSpacing
        anchors.rightMargin: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // ---- 快速启动卡：当前实例、启动/停止、阶段、失败原因与恢复建议 ----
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
                        text: qsTrId("home.home.quickLaunch.title")
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Button {
                        objectName: "openInstancesButton"
                        text: qsTrId("home.home.quickLaunch.manageInstances")
                        icon.name: "view-list-details"
                        onClicked: page.navigate("instances")
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.hasInstances
                    QQC2.Label { text: qsTrId("home.home.instanceLabel"); color: Kirigami.Theme.textColor }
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
                    QQC2.Button {
                        objectName: "homeManageInstanceButton"
                        text: qsTrId("home.home.instanceManage")
                        icon.name: "configure"
                        enabled: page.currentInstanceId.length > 0
                        onClicked: page.openInstanceManage()
                    }
                }

                QQC2.Label {
                    objectName: "homeEmptyState"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: !page.hasInstances
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.home.empty")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: !page.hasInstances
                    QQC2.Button {
                        objectName: "homeAddInstanceButton"
                        text: qsTrId("home.common.addInstance")
                        highlighted: true
                        icon.name: "list-add"
                        onClicked: page.openNewInstance()
                    }
                    QQC2.Button {
                        objectName: "homeEmptyImportButton"
                        text: qsTrId("home.common.importLocalGame")
                        icon.name: "document-import"
                        onClicked: page.openImportDialog()
                    }
                    QQC2.Button {
                        objectName: "homeEmptyPackButton"
                        text: qsTrId("home.common.importPack")
                        icon.name: "package-x-generic"
                        onClicked: page.openPackImport()
                    }
                    Item { Layout.fillWidth: true }
                }

                QQC2.Label {
                    objectName: "homeIdentity"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.home.identity").arg(page.accountsController && page.accountsController.currentAccountName
                                                ? page.accountsController.currentAccountName
                                                : (page.controller ? page.controller.identitySummary : "—"))
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "launchButton"
                        highlighted: true
                        // 启动时由控制器按检查设置自动核对；失败后仍可重试（不依赖手动检查按钮）。
                        enabled: page.controller
                                 ? (page.launchBusy ? true
                                                    : (page.hasInstances && (typeof page.controller.launchInstance === "function" || page.controller.canLaunch === true)))
                                 : false
                        icon.name: page.launchBusy ? "process-stop" : "media-playback-start"
                        text: page.launchBusy ? (page.controller && page.controller.launchState === "running" ? qsTrId("home.common.stopGame") : qsTrId("home.common.cancelStart"))
                                              : qsTrId("home.launch")
                        onClicked: page.launchOrStop()
                    }
                    QQC2.BusyIndicator {
                        running: page.controller ? page.controller.launchState === "preparing" : false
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
                        text: page.controller ? (page.controller.launchPhaseText || "") : ""
                    }
                }

                QQC2.Label {
                    objectName: "launchDetail"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller ? (page.controller.launchDetail || "") : ""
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
                        text: page.controller ? qsTrId("home.home.launch.reason").arg(page.controller.launchFailureReason) : ""
                    }
                    QQC2.Label {
                        objectName: "launchSuggestion"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: page.controller ? qsTrId("home.common.recoverySuggestion").arg(page.controller.launchSuggestion) : ""
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "launchLogToggleButton"
                            text: page.logExpanded ? qsTrId("home.home.log.collapse") : qsTrId("home.home.log.expand")
                            visible: page.controller ? (page.controller.launchLogExcerpt || "").length > 0 : false
                            onClicked: page.logExpanded = !page.logExpanded
                        }
                        QQC2.Button {
                            objectName: "copyLaunchDiagnosticsButton"
                            text: qsTrId("home.common.copyDiagnostics")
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
                        text: page.controller ? (page.controller.launchLogExcerpt || "") : ""
                    }
                }

                QQC2.Label {
                    objectName: "homeActionMessage"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.negativeTextColor
                    text: {
                        if (page.actionMessage.length > 0)
                            return page.actionMessage
                        if (page.controller && page.controller.launchState !== "failed")
                            return page.controller.actionError || ""
                        return ""
                    }
                }

                QQC2.Label {
                    objectName: "homeLatestRelease"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller
                          ? (page.controller.latestRelease.length > 0
                             ? (page.controller.latestSnapshot.length > 0
                                ? Format.formatArgs(qsTrId("home.home.latest.withSnapshot"), [page.controller.latestRelease, page.controller.latestSnapshot])
                                : qsTrId("home.home.latest.release").arg(page.controller.latestRelease))
                             : "")
                          : ""
                }
            }
        }

        // ---- 游戏目录、账号与实例位置 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 3
                    text: qsTrId("home.home.section.gameDirAndAccounts")
                    color: Kirigami.Theme.textColor
                }
                Shared.GameDirectoryBar { Layout.fillWidth: true }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.home.section.gameDirNote")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "openInstanceFolderButton"
                        text: qsTrId("home.common.openInstanceFolder")
                        icon.name: "folder-open"
                        enabled: page.currentInstanceId.length > 0
                        onClicked: page.openInstanceFolder()
                    }
                    QQC2.Button {
                        objectName: "openAccountsButton"
                        text: qsTrId("home.home.manageAccounts")
                        icon.name: "user-identity"
                        onClicked: page.navigate("accounts")
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }

        // ---- 诊断与窗口行为：脱敏诊断文本、复制与窗口策略提示 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 3
                    text: qsTrId("home.home.diagnostics.title")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.home.diagnostics.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "diagnosticsToggleButton"
                        text: page.diagnosticsExpanded ? qsTrId("home.home.diagnostics.collapse") : qsTrId("home.home.diagnostics.expand")
                        onClicked: page.diagnosticsExpanded = !page.diagnosticsExpanded
                    }
                    QQC2.Button {
                        objectName: "copyDiagnosticsButton"
                        text: qsTrId("home.common.copyDiagnostics")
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
                    text: qsTrId("home.home.diagnostics.privacy")
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        objectName: "windowPolicyText"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: qsTrId("home.home.windowBehavior").arg(page.controller ? page.controller.windowPreferenceText : "—")
                    }
                    QQC2.Button {
                        objectName: "windowSettingsButton"
                        text: qsTrId("home.home.goSettings")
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
                    text: qsTrId("home.home.shortcuts.title")
                    color: Kirigami.Theme.textColor
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "openDownloadButton"
                        text: qsTrId("home.home.shortcuts.download")
                        icon.name: "download"
                        onClicked: page.navigate("download")
                    }
                    QQC2.Button {
                        objectName: "openPackImportButton"
                        text: qsTrId("home.common.importPack")
                        icon.name: "package-x-generic"
                        onClicked: page.openPackImport()
                    }
                    QQC2.Button {
                        objectName: "openModsButton"
                        text: qsTrId("home.home.shortcuts.mods")
                        icon.name: "plugins"
                        onClicked: page.navigate("mods")
                    }
                    QQC2.Button {
                        objectName: "openImportButton"
                        text: qsTrId("home.common.importLocalGame")
                        icon.name: "document-import"
                        onClicked: page.openImportDialog()
                    }
                    QQC2.Button {
                        objectName: "openAccountsButton"
                        text: qsTrId("home.nav.accounts")
                        icon.name: "user-identity"
                        onClicked: page.navigate("accounts")
                    }
                    QQC2.Button {
                        objectName: "openSettingsButton"
                        text: qsTrId("home.nav.settings")
                        icon.name: "configure"
                        onClicked: page.navigate("settings")
                    }
                }
            }
        }
    }

    // 本地导入（目录/实验版压缩包）：与实例页共用同一对话框。
    ImportDialogLoader {
        id: importLoader
        instancesController: page.controller
    }

    // 字段与控制器双向同步：选择实例等外部改动经这里回填下拉框。
    Connections {
        target: page.controller
        enabled: page.controller !== null
        function onCurrentInstanceChanged() {
            if (page.controller)
                instanceCombo.currentIndex = page.controller.currentInstanceIndex
        }
    }

    Component.onCompleted: {
        if (page.controller && typeof page.controller.refreshVersions === "function")
            page.controller.refreshVersions()
    }
}