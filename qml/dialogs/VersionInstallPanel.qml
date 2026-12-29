// 版本安装/更改面板：由 InstanceVersionPane 在 beginInstall(id) 成功后按需加载，覆盖「版本」分区内容。
// 只读绑定 versionInstaller（独立 DownloadController：官方版本清单、加载器族/构建、OptiFine 发行版/本地包/官网）；
// 应用与冲突处理走 versionManager（ComponentManager：applyInstall / offerAlternatives / chooseAlternative / cancel）。
// 面板不直接调用 beginInstall / endInstall：打开与退出释放由 InstanceVersionPane 负责。
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

Item {
    id: panel
    objectName: "versionInstallPanel"

    // 由 InstanceVersionPane 注入。
    property var manager: null
    property var installer: null
    property string instanceId: ""
    // change：更改版本（本地已有版本 + 官方版本清单 + 加载器 + OptiFine）；
    // loader：安装 Mod 加载器（保持当前版本）；optifine：管理 OptiFine（保持当前版本与加载器）。
    property string mode: "change"
    property var info: ({})
    // 由 InstanceVersionPane 注入：目标实例正在运行或准备启动（运行/准备启动时禁用修改并显示原因）。
    property bool launchBlocked: false
    property string launchBlockedReason: ""

    signal closeRequested()
    signal localVersionRequested(string path)

    readonly property var ctrl: panel.installer
    readonly property bool busy: panel.manager ? panel.manager.busy === true : false
    readonly property string activeId: panel.manager ? String(panel.manager.activeId || "") : ""
    // 另一个实例持有安装会话时，不采用它的错误与状态。
    readonly property bool foreignSession: panel.activeId !== "" && panel.activeId !== panel.instanceId
    // 本实例持有当前安装会话（activeId 只绑定发起实例）；只有自有会话才允许应用与取消。
    readonly property bool ownsSession: panel.instanceId.length > 0 && panel.activeId === panel.instanceId
    // 运行/准备启动或外来会话时禁止修改与取消：不写实例、不改共享安装器选择、不取消对方任务。
    readonly property string blockReason: {
        if (panel.launchBlocked)
            return panel.launchBlockedReason.length > 0 ? panel.launchBlockedReason
                                                        : "该实例正在启动准备或运行中，暂不能修改版本组件；目录查看、搜索与刷新仍可用。"
        if (panel.foreignSession)
            return "另一个实例正在进行安装会话，请先关闭它；本面板不会修改或取消对方的任务。"
        return ""
    }
    readonly property bool editable: panel.blockReason.length === 0
    // 仅本实例自己的在途任务显示忙碌与取消；外来任务的忙碌状态不得误显示/误取消。
    readonly property bool ownBusy: panel.busy && panel.ownsSession
    // 面板只显示本实例自己的消息与候选：跨窗口按稳定实例 id（owner）隔离，旧控制器没有 owner 时退回会话归属。
    readonly property string managerError: {
        if (!panel.manager || panel.foreignSession) return ""
        var owner = String(panel.manager.errorOwnerId || "")
        if (owner.length > 0) return owner === panel.instanceId ? String(panel.manager.error || "") : ""
        return String(panel.manager.error || "")
    }
    readonly property string managerStatus: {
        if (!panel.manager || panel.foreignSession) return ""
        var owner = String(panel.manager.statusOwnerId || "")
        if (owner.length > 0) return owner === panel.instanceId ? String(panel.manager.status || "") : ""
        return String(panel.manager.status || "")
    }
    readonly property var alternatives: {
        if (!panel.manager || !panel.manager.alternatives) return []
        var list = panel.manager.alternatives
        var owner = String(panel.manager.alternativesOwnerId || "")
        if (owner.length > 0) return owner === panel.instanceId ? list : []
        return list
    }

    // 面板本地状态：具体原因/提示优先于控制器状态，避免瞬时信息被覆盖。
    property string localError: ""
    property string localNotice: ""
    // 无法证明存在兼容备选时禁止应用，直到玩家调整选择（选择签名变化自动解除）。
    property bool blocked: false
    property bool alternativesOpen: false
    property int selectedAlt: 0
    property bool applyRequested: false
    // 玩家调整选择后，控制器里旧的冲突/失败原因先隐藏（控制器会在下一次操作时自行清除）。
    property string dismissedError: ""

    readonly property string displayError: panel.localError.length > 0 ? panel.localError
        : (panel.managerError.length > 0 && panel.managerError !== panel.dismissedError ? panel.managerError : "")
    readonly property string footerStatus: panel.localNotice.length > 0 ? panel.localNotice : panel.managerStatus
    readonly property string modeTitle: panel.mode === "loader" ? "安装 Mod 加载器"
                                        : (panel.mode === "optifine" ? "管理 OptiFine" : "更改版本")

    // ---- versionInstaller 选择状态（全部 typeof/空值守卫，缺上下文时退回只读摘要） ----
    readonly property var versionModel: panel.ctrl ? panel.ctrl.versionModel : null
    readonly property string selectedVersionId: panel.ctrl ? String(panel.ctrl.selectedVersionId || "") : ""
    readonly property bool catalogLoading: panel.ctrl ? panel.ctrl.catalogLoading === true : false
    readonly property bool catalogLoaded: panel.ctrl ? panel.ctrl.catalogLoaded === true : false
    readonly property string catalogError: panel.ctrl ? String(panel.ctrl.catalogError || "") : ""
    readonly property string versionSearchText: panel.versionModel ? String(panel.versionModel.search || "") : ""
    readonly property bool versionListEmpty: panel.versionModel ? panel.versionModel.empty === true : true
    readonly property bool versionModelReady: panel.versionModel !== null && panel.ctrl !== null

    readonly property var loaderFamilies: panel.ctrl && panel.ctrl.loaderFamilies ? panel.ctrl.loaderFamilies : []
    readonly property string loaderFamilyKey: panel.ctrl ? String(panel.ctrl.loaderFamily || "") : ""
    readonly property var currentFamily: {
        for (var i = 0; i < panel.loaderFamilies.length; ++i) {
            if (String(panel.loaderFamilies[i].key) === panel.loaderFamilyKey)
                return panel.loaderFamilies[i]
        }
        return null
    }
    readonly property var loaderEntries: panel.currentFamily ? (panel.currentFamily.entries || []) : []
    readonly property string loaderBuildValue: panel.ctrl ? String(panel.ctrl.loaderBuild || "") : ""
    readonly property string loaderFamilyName: panel.currentFamily && panel.currentFamily.name ? String(panel.currentFamily.name)
                                                 : (panel.ctrl ? String(panel.ctrl.loaderFamilyName || "") : "")
    readonly property bool loadersLoading: panel.ctrl ? panel.ctrl.loadersLoading === true : false
    readonly property string loaderErrorText: panel.currentFamily && (panel.currentFamily.error || "") !== ""
                                              ? String(panel.currentFamily.error)
                                              : (panel.ctrl ? String(panel.ctrl.loaderError || "") : "")
    readonly property string loaderStatusText: {
        if (panel.currentFamily && (panel.currentFamily.status || "") !== "")
            return String(panel.currentFamily.status)
        return panel.ctrl ? String(panel.ctrl.loaderStatus || "") : ""
    }

    readonly property var optiFineBuilds: panel.ctrl && panel.ctrl.optiFineBuilds ? panel.ctrl.optiFineBuilds : []
    readonly property string optiFineBuildValue: panel.ctrl ? String(panel.ctrl.optiFineBuild || "") : ""
    readonly property bool optiFineEnabled: panel.ctrl ? panel.ctrl.optiFineEnabled === true : false
    readonly property bool optiFineLoading: panel.ctrl ? panel.ctrl.optiFineLoading === true : false
    readonly property string optiFineStatus: panel.ctrl ? String(panel.ctrl.optiFineStatus || "") : ""
    readonly property string optiFineGuidance: panel.ctrl ? String(panel.ctrl.optiFineGuidance || "") : ""
    readonly property string optiFinePackagePath: panel.ctrl ? String(panel.ctrl.optiFinePackagePath || "") : ""
    readonly property string optiFinePackageMessage: panel.ctrl ? String(panel.ctrl.optiFinePackageMessage || "") : ""
    readonly property string optiFinePackageProblem: panel.ctrl ? String(panel.ctrl.optiFinePackageProblem || "") : ""
    readonly property string optiFinePageUrl: panel.ctrl ? String(panel.ctrl.optiFinePageUrl || "") : ""
    readonly property var optiFineOptions: {
        var list = [{ build: "", label: "不安装 OptiFine" }]
        var builds = panel.optiFineBuilds || []
        for (var i = 0; i < builds.length; ++i)
            list.push({ build: String(builds[i].build || ""), label: String(builds[i].label || builds[i].displayName || builds[i].build || "") })
        return list
    }

    readonly property var localVersions: panel.info && panel.info.localVersions ? panel.info.localVersions : []
    readonly property string currentVersionText: {
        if (panel.selectedVersionId.length > 0) return panel.selectedVersionId
        if (panel.info && panel.info.minecraft) return String(panel.info.minecraft)
        return "尚未选择"
    }
    readonly property string currentLoaderText: {
        if (panel.loaderFamilyKey === "" || panel.loaderFamilyKey === "none")
            return "原版（无加载器）"
        return panel.loaderFamilyName.length > 0 ? panel.loaderFamilyName : panel.loaderFamilyKey
    }
    readonly property string currentOptiFineText: {
        if (!panel.optiFineEnabled) return "不安装"
        var label = panel.optiFineBuildValue
        for (var i = 0; i < panel.optiFineBuilds.length; ++i) {
            if (String(panel.optiFineBuilds[i].build || "") === panel.optiFineBuildValue)
                label = String(panel.optiFineBuilds[i].label || panel.optiFineBuilds[i].displayName || label)
        }
        return label.length > 0 ? label : "已启用"
    }

    // 任何选择变化都视为玩家在调整，解除「无法证明兼容」的拦截并收起旧备选。
    readonly property string selectionSignature: [panel.selectedVersionId, panel.loaderFamilyKey,
                                                   panel.loaderBuildValue, panel.optiFineBuildValue,
                                                   panel.optiFinePackagePath].join("|")
    onSelectionSignatureChanged: {
        var hadIssue = panel.localError.length > 0 || panel.managerError.length > 0 || panel.blocked
        panel.localError = ""
        panel.localNotice = hadIssue ? "已调整选择；点击「安装并应用」应用更改。" : ""
        panel.blocked = false
        panel.alternativesOpen = false
        panel.selectedAlt = 0
        if (hadIssue) panel.dismissedError = panel.managerError
    }
    onManagerErrorChanged: {
        if (panel.managerError.length === 0) panel.dismissedError = ""
    }

    readonly property bool offerVisible: panel.manager !== null
                                          && typeof panel.manager.offerAlternatives === "function"
                                          && panel.displayError.length > 0 && !panel.busy
    readonly property bool applyEnabled: panel.manager !== null
                                          && typeof panel.manager.applyInstall === "function"
                                          && !panel.busy && !panel.blocked && panel.instanceId.length > 0
                                          && panel.editable && panel.ownsSession
    readonly property string applyDisabledReason: {
        if (panel.manager === null || typeof panel.manager.applyInstall !== "function")
            return "版本管理不可用：无法应用更改。"
        if (panel.instanceId.length === 0)
            return "实例标识为空，无法应用更改。"
        if (panel.blockReason.length > 0)
            return panel.blockReason
        if (!panel.ownsSession)
            return "当前安装会话不属于本实例，请返回版本列表后重新打开安装面板。"
        if (panel.busy)
            return "正在应用更改，请稍候…"
        if (panel.blocked)
            return "当前选择无法证明兼容，已保留现状；请调整选择后再试。"
        return ""
    }

    function localPath(url) {
        var text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function loaderFamilyIndex() {
        for (var i = 0; i < panel.loaderFamilies.length; ++i) {
            if (String(panel.loaderFamilies[i].key) === panel.loaderFamilyKey) return i
        }
        return panel.loaderFamilies.length > 0 ? 0 : -1
    }
    function loaderBuildIndex() {
        for (var i = 0; i < panel.loaderEntries.length; ++i) {
            if (String(panel.loaderEntries[i].build) === panel.loaderBuildValue) return i
        }
        return panel.loaderEntries.length > 0 ? 0 : -1
    }
    function optiFineIndex() {
        if (panel.optiFineBuildValue === "") return 0
        for (var i = 0; i < panel.optiFineBuilds.length; ++i) {
            if (String(panel.optiFineBuilds[i].build) === panel.optiFineBuildValue) return i + 1
        }
        return 0
    }

    function chooseVersion(versionId) {
        if (panel.busy || !panel.editable || !panel.ctrl || typeof panel.ctrl.selectVersion !== "function" || !versionId) return
        panel.localError = ""
        panel.ctrl.selectVersion(String(versionId))
    }
    function chooseFamily(index) {
        if (panel.busy || !panel.editable || !panel.ctrl || typeof panel.ctrl.selectLoaderFamily !== "function") return
        var families = panel.loaderFamilies
        if (index >= 0 && index < families.length)
            panel.ctrl.selectLoaderFamily(String(families[index].key || ""))
    }
    function chooseBuild(index) {
        if (panel.busy || !panel.editable || !panel.ctrl || typeof panel.ctrl.selectLoaderBuild !== "function") return
        var entries = panel.loaderEntries
        if (index >= 0 && index < entries.length)
            panel.ctrl.selectLoaderBuild(String(entries[index].build || ""))
    }
    function chooseOptiFine(index) {
        if (panel.busy || !panel.editable || !panel.ctrl || typeof panel.ctrl.selectOptiFine !== "function") return
        var options = panel.optiFineOptions
        if (index >= 0 && index < options.length)
            panel.ctrl.selectOptiFine(String(options[index].build || ""))
    }
    function setSearch(text) {
        if (panel.versionModel && typeof panel.versionModel.setSearch === "function")
            panel.versionModel.setSearch(String(text || ""))
    }
    function retryCatalog() {
        if (!panel.ctrl) return
        panel.localError = ""
        if (typeof panel.ctrl.loadCatalog === "function") panel.ctrl.loadCatalog()
        else if (typeof panel.ctrl.refresh === "function") panel.ctrl.refresh()
    }

    // 应用：只调整选择不算生效；必须显式点击这里。冲突时控制器返回 false 并给出原因，
    // 失败原因由 managerError/localError 展示，玩家可再点「换成兼容版本」。
    function checkApplied() {
        if (!panel.applyRequested) return
        if (panel.busy) return
        panel.applyRequested = false
        if (panel.managerError === "" && panel.localError === "")
            panel.localNotice = "更改已应用，可点击「返回版本列表」查看结果。"
    }
    function applyInstall() {
        if (!panel.applyEnabled) {
            if (panel.applyDisabledReason.length > 0) panel.localNotice = panel.applyDisabledReason
            return false
        }
        panel.localError = ""
        panel.localNotice = ""
        panel.dismissedError = ""
        panel.alternativesOpen = false
        panel.applyRequested = true
        var ok = panel.manager.applyInstall(panel.instanceId)
        if (!ok) {
            panel.applyRequested = false
            var reason = panel.managerError.length > 0 ? panel.managerError : ""
            panel.localError = reason.length > 0 ? reason : "未能应用更改，请查看原因后重试。"
            return false
        }
        panel.checkApplied()
        return true
    }
    // 换成兼容版本：由控制器核对并给出有依据的候选；无法证明兼容时禁止应用并保留现状。
    // 控制器可能已在冲突时预置候选，这里再向它确认一次并展示。
    function offerAlternatives() {
        panel.localNotice = ""
        if (!panel.editable) {
            panel.localError = panel.blockReason
            return
        }
        var previousError = panel.displayError
        if (!panel.manager || typeof panel.manager.offerAlternatives !== "function") {
            panel.localError = previousError.length > 0 ? previousError : "当前没有可用的兼容版本候选。"
            panel.blocked = true
            panel.localNotice = "无法证明存在兼容的备选版本，已保留现状；请调整选择后再试。"
            return
        }
        var ok = panel.manager.offerAlternatives(panel.instanceId)
        var list = panel.manager.alternatives ? panel.manager.alternatives : []
        if (ok && list.length > 0) {
            panel.localError = ""
            panel.dismissedError = ""
            panel.alternativesOpen = true
            panel.selectedAlt = 0
            return
        }
        panel.alternativesOpen = false
        if (panel.managerError.length > 0) {
            // 控制器仍报告冲突且拿不出有依据的备选：禁止应用，保留现状。
            panel.blocked = true
            panel.localNotice = "无法证明存在兼容的备选版本，已保留现状；请调整选择后再试。"
        } else {
            // 不是兼容冲突（例如缺少本地安装包/清单未就绪）：不拦截重试，保留原因提示。
            panel.blocked = false
            if (panel.localError.length === 0)
                panel.localError = previousError.length > 0 ? previousError : "当前选择没有需要处理的兼容冲突；请按原因调整后重试。"
            panel.localNotice = "当前选择没有需要处理的兼容冲突；请按原因调整后重试。"
        }
    }
    function confirmAlternative() {
        if (!panel.manager || typeof panel.manager.chooseAlternative !== "function") {
            panel.localError = "无法选择该备选版本。"
            return
        }
        if (!panel.editable) {
            panel.localError = panel.blockReason
            return
        }
        if (panel.selectedAlt < 0 || panel.selectedAlt >= panel.alternatives.length) {
            panel.localError = "请先选择一个备选版本。"
            return
        }
        panel.localError = ""
        var ok = panel.manager.chooseAlternative(panel.instanceId, panel.selectedAlt)
        if (!ok) {
            var reason = panel.managerError.length > 0 ? panel.managerError : ""
            panel.localError = reason.length > 0 ? reason : "未能切换到该备选版本，已保留当前配置。"
            return
        }
        panel.alternativesOpen = false
        panel.selectedAlt = 0
        panel.localNotice = "已按选择调整备选版本；确认后再点击「安装并应用」才会生效。"
    }
    // 取消在途操作：只取消本实例自己持有且确实在途的任务；不把它当成“已应用”。
    // 外来会话/非自有会话绝不取消（即使全局 busy 为真）；操作层兜底，绕过 disabled 控件也不会串任务。
    function cancelOperation() {
        if (!panel.manager || typeof panel.manager.cancel !== "function") return
        if (!panel.busy) return
        if (!panel.ownsSession || panel.foreignSession) {
            panel.localNotice = panel.foreignSession ? "另一个实例正在进行安装会话；不会取消对方的任务。"
                                                      : "当前安装会话不属于本实例；不会取消其他任务。"
            return
        }
        panel.applyRequested = false
        panel.localError = ""
        panel.localNotice = ""
        panel.manager.cancel()
    }
    // 本地版本切换会释放本实例会话并调用 action localVersion；运行/外来会话时在操作层直接拒绝。
    function requestLocalVersion(path) {
        if (!panel.editable) {
            panel.localNotice = panel.blockReason
            return
        }
        panel.localVersionRequested(String(path || ""))
    }
    function clearOptiFinePackage() {
        if (!panel.editable) {
            panel.localNotice = panel.blockReason
            return
        }
        if (panel.ctrl && typeof panel.ctrl.clearOptiFinePackage === "function")
            panel.ctrl.clearOptiFinePackage()
    }

    Connections {
        target: panel.manager
        function onChanged(id) {
            if (panel.applyRequested && (String(id) === panel.instanceId || String(id) === ""))
                panel.checkApplied()
        }
        function onBusyChanged() { panel.checkApplied() }
    }

    // 进入/离开或切换模式时清理瞬态提示。
    onModeChanged: {
        panel.localError = ""
        panel.localNotice = ""
        panel.blocked = false
        panel.alternativesOpen = false
        panel.selectedAlt = 0
        panel.applyRequested = false
    }
    Component.onCompleted: panel.setSearch("")

    ColumnLayout {
        anchors.fill: parent
        spacing: Kirigami.Units.smallSpacing

        // ---- 头部：返回、标题、忙碌/取消 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Button {
                objectName: "versionInstallBackButton"
                text: "返回版本列表"
                icon.name: "go-previous"
                onClicked: panel.closeRequested()
                QQC2.ToolTip.visible: backHover.hovered
                QQC2.ToolTip.text: panel.foreignSession || !panel.ownsSession
                                   ? "关闭本实例的安装面板；不会释放或取消另一个实例的会话"
                                   : "关闭安装面板并释放安装会话；已经应用的更改会保留"
                HoverHandler { id: backHover }
            }
            Kirigami.Heading {
                objectName: "versionInstallTitle"
                Layout.fillWidth: true
                level: 3
                text: panel.modeTitle
                elide: Text.ElideRight
            }
            QQC2.BusyIndicator {
                visible: panel.ownBusy
                running: visible
                implicitWidth: Kirigami.Units.iconSizes.small
                implicitHeight: Kirigami.Units.iconSizes.small
            }
            QQC2.Button {
                objectName: "versionInstallCancelButton"
                visible: panel.ownBusy
                enabled: panel.ownsSession && !panel.foreignSession
                text: "取消操作"
                icon.name: "process-stop"
                onClicked: panel.cancelOperation()
            }
        }

        // 运行/准备启动或外来会话时的原因提示（与禁用状态同源，始终可见）。
        QQC2.Label {
            objectName: "versionInstallBlockReasonLabel"
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.negativeTextColor
            text: panel.blockReason
        }

        // ---- 错误 / 冲突原因 + 换成兼容版本 / 备选确认 ----
        Rectangle {
            id: errorBox
            objectName: "versionInstallErrorBox"
            Layout.fillWidth: true
            visible: panel.displayError.length > 0 || panel.alternativesOpen
            radius: Kirigami.Units.cornerRadius
            color: Kirigami.Theme.negativeBackgroundColor
            border.width: 1
            border.color: Kirigami.Theme.negativeTextColor
            implicitHeight: errorColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
            ColumnLayout {
                id: errorColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: Kirigami.Units.smallSpacing
                spacing: Kirigami.Units.smallSpacing
                QQC2.Label {
                    objectName: "versionInstallErrorLabel"
                    Layout.fillWidth: true
                    visible: panel.displayError.length > 0
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.negativeTextColor
                    text: panel.displayError
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: panel.offerVisible
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "versionAlternativesButton"
                        text: "换成兼容版本"
                        icon.name: "dialog-ok-apply"
                        enabled: !panel.ownBusy && panel.editable
                        onClicked: panel.offerAlternatives()
                        QQC2.ToolTip.visible: altHover.hovered
                        QQC2.ToolTip.text: "由版本管理核对并列出有依据的兼容备选；选中并确认后仍需点击「安装并应用」"
                        HoverHandler { id: altHover }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.negativeTextColor
                        text: "当前选择与实例现有组件冲突；未经你确认不会改动任何选择。"
                    }
                }
                // 有依据的备选：先选中，再点确认；确认只调整选择，不自动应用。
                ColumnLayout {
                    objectName: "versionAlternativesBox"
                    Layout.fillWidth: true
                    visible: panel.alternativesOpen && panel.alternatives.length > 0
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font.bold: true
                        color: Kirigami.Theme.textColor
                        text: "可证明兼容的备选（选择并确认后才调整；确认后仍需点击「安装并应用」）"
                    }
                    Repeater {
                        model: panel.alternatives
                        delegate: Rectangle {
                            id: altRow
                            required property var modelData
                            required property int index
                            readonly property bool picked: panel.selectedAlt === altRow.index
                            Layout.fillWidth: true
                            objectName: "versionAlternativeRow-" + altRow.index
                            radius: Kirigami.Units.cornerRadius
                            color: altRow.picked ? Kirigami.Theme.alternateBackgroundColor : "transparent"
                            border.width: 1
                            border.color: altRow.picked ? Kirigami.Theme.highlightColor : "transparent"
                            implicitHeight: altContent.implicitHeight + Kirigami.Units.smallSpacing
                            RowLayout {
                                id: altContent
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.margins: Kirigami.Units.smallSpacing
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.RadioButton {
                                    objectName: "versionAlternativeRadio-" + altRow.index
                                    checked: altRow.picked
                                    enabled: !panel.ownBusy && panel.editable
                                    onClicked: panel.selectedAlt = altRow.index
                                    Accessible.name: String(altRow.modelData.title || "")
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 0
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: String(altRow.modelData.title || "")
                                        wrapMode: Text.WrapAnywhere
                                        color: Kirigami.Theme.textColor
                                        font.bold: altRow.picked
                                    }
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: String(altRow.modelData.description || "")
                                        visible: text.length > 0
                                        wrapMode: Text.WrapAnywhere
                                        font: Kirigami.Theme.smallFont
                                        color: Kirigami.Theme.neutralTextColor
                                    }
                                }
                            }
                            TapHandler { enabled: !panel.ownBusy && panel.editable; onTapped: panel.selectedAlt = altRow.index }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        Item { Layout.fillWidth: true }
                        QQC2.Button {
                            objectName: "versionAlternativeCancelButton"
                            text: "取消"
                            enabled: !panel.ownBusy
                            onClicked: {
                                panel.alternativesOpen = false
                                panel.selectedAlt = 0
                            }
                        }
                        QQC2.Button {
                            objectName: "versionAlternativeConfirmButton"
                            text: "确认换成兼容版本"
                            icon.name: "dialog-ok-apply"
                            highlighted: true
                            enabled: !panel.ownBusy && panel.editable && panel.alternatives.length > 0
                            onClicked: panel.confirmAlternative()
                        }
                    }
                }
            }
        }

        // ---- 主体：可滚动设置区 ----
        QQC2.ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            QQC2.ScrollBar.vertical.policy: QQC2.ScrollBar.AsNeeded
            ColumnLayout {
                id: content
                width: scroll.availableWidth
                spacing: Kirigami.Units.largeSpacing

                // 保持当前版本/加载器时的只读摘要。
                Rectangle {
                    objectName: "versionInstallSummary"
                    Layout.fillWidth: true
                    visible: panel.mode !== "change"
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.alternateBackgroundColor
                    implicitHeight: summaryColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                    ColumnLayout {
                        id: summaryColumn
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.margins: Kirigami.Units.smallSpacing
                        spacing: 2
                        QQC2.Label {
                            objectName: "versionInstallCurrentVersionLabel"
                            Layout.fillWidth: true
                            wrapMode: Text.WrapAnywhere
                            text: "游戏版本：" + panel.currentVersionText
                        }
                        QQC2.Label {
                            objectName: "versionInstallCurrentLoaderLabel"
                            Layout.fillWidth: true
                            wrapMode: Text.WrapAnywhere
                            text: "模组加载器：" + panel.currentLoaderText
                        }
                        QQC2.Label {
                            objectName: "versionInstallCurrentOptiFineLabel"
                            Layout.fillWidth: true
                            wrapMode: Text.WrapAnywhere
                            text: "OptiFine：" + panel.currentOptiFineText
                        }
                    }
                }

                // ======== 游戏版本（change 模式） ========
                ColumnLayout {
                    objectName: "versionInstallVersionSection"
                    Layout.fillWidth: true
                    visible: panel.mode === "change"
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading { level: 3; text: "游戏版本"; color: Kirigami.Theme.textColor }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "从官网清单选择要安装或切换到的版本；已安装的本地版本可直接切换，不会改写共享原版 JAR。"
                    }

                    // 本地已有版本：立即切换（由 InstanceVersionPane 释放安装会话后调用 action localVersion）。
                    ColumnLayout {
                        objectName: "versionLocalVersionsBox"
                        Layout.fillWidth: true
                        visible: panel.localVersions.length > 0
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Label {
                            Layout.fillWidth: true
                            font.bold: true
                            color: Kirigami.Theme.textColor
                            text: "本地已有版本"
                        }
                        Repeater {
                            model: panel.localVersions
                            delegate: Rectangle {
                                id: localRow
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                objectName: "versionLocalVersionRow-" + localRow.index
                                radius: Kirigami.Units.cornerRadius
                                color: Kirigami.Theme.alternateBackgroundColor
                                implicitHeight: Math.max(localContent.implicitHeight + Kirigami.Units.smallSpacing, Kirigami.Units.gridUnit * 2.2)
                                RowLayout {
                                    id: localContent
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.margins: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0
                                        QQC2.Label {
                                            Layout.fillWidth: true
                                            objectName: "versionLocalVersionTitle-" + localRow.index
                                            text: String(localRow.modelData.title || "")
                                            elide: Text.ElideRight
                                            color: Kirigami.Theme.textColor
                                        }
                                        QQC2.Label {
                                            Layout.fillWidth: true
                                            objectName: "versionLocalVersionPath-" + localRow.index
                                            text: String(localRow.modelData.path || "")
                                            elide: Text.ElideMiddle
                                            font: Kirigami.Theme.smallFont
                                            color: Kirigami.Theme.neutralTextColor
                                        }
                                    }
                                    QQC2.Button {
                                        objectName: "versionLocalUseButton-" + localRow.index
                                        text: "使用此版本"
                                        enabled: !panel.ownBusy && panel.editable
                                        onClicked: panel.requestLocalVersion(String(localRow.modelData.path || ""))
                                    }
                                }
                            }
                        }
                    }

                    // 官方清单：搜索 + 分区列表。
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.TextField {
                            id: versionSearchField
                            objectName: "versionInstallSearchField"
                            Layout.fillWidth: true
                            placeholderText: "搜索官方版本（如 1.20.1）…"
                            enabled: panel.versionModelReady && !panel.ownBusy
                            selectByMouse: true
                            onTextEdited: panel.setSearch(text)
                            Keys.onEscapePressed: {
                                text = ""
                                panel.setSearch("")
                            }
                        }
                        QQC2.Button {
                            objectName: "versionInstallCatalogRetryButton"
                            text: "重试"
                            visible: panel.catalogError.length > 0 && !panel.catalogLoading
                            enabled: !panel.busy
                            onClicked: panel.retryCatalog()
                        }
                    }
                    QQC2.Label {
                        objectName: "versionInstallCatalogStatusLabel"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.WordWrap
                        color: panel.catalogError.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                        font: Kirigami.Theme.smallFont
                        text: {
                            if (panel.catalogLoading && !panel.catalogLoaded) return "正在读取官方版本清单…"
                            if (panel.catalogError.length > 0) return "无法读取版本清单：" + panel.catalogError
                            if (panel.catalogLoaded && panel.versionListEmpty && panel.versionSearchText.length > 0) return "没有匹配「" + panel.versionSearchText + "」的版本。"
                            if (panel.catalogLoaded && panel.versionListEmpty) return "官方版本清单为空。"
                            if (!panel.versionModelReady) return "版本清单不可用。"
                            return ""
                        }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        visible: panel.versionModelReady
                        radius: Kirigami.Units.cornerRadius
                        color: Kirigami.Theme.alternateBackgroundColor
                        border.width: 1
                        border.color: Kirigami.Theme.backgroundColor
                        implicitHeight: versionList.implicitHeight + Kirigami.Units.smallSpacing * 2
                        ListView {
                            id: versionList
                            objectName: "versionInstallVersionList"
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: Kirigami.Units.smallSpacing
                            height: Math.min(contentHeight, Kirigami.Units.gridUnit * 10)
                            clip: true
                            spacing: 1
                            boundsBehavior: Flickable.StopAtBounds
                            model: panel.versionModel
                            QQC2.ScrollBar.vertical: QQC2.ScrollBar { policy: QQC2.ScrollBar.AsNeeded }
                            delegate: Rectangle {
                                id: versionRow
                                required property string type
                                required property string partition
                                required property string label
                                required property int count
                                required property bool expanded
                                required property string versionId
                                required property string tag
                                required property bool isLatestRelease
                                readonly property bool isHeader: versionRow.type === "header"
                                readonly property bool selected: !versionRow.isHeader && versionRow.versionId === panel.selectedVersionId
                                width: Math.max(0, versionList.width - Kirigami.Units.gridUnit * 1.3)
                                height: versionRow.isHeader ? Math.round(Kirigami.Units.gridUnit * 1.8)
                                                            : Math.round(Kirigami.Units.gridUnit * 2.0)
                                radius: Kirigami.Units.smallSpacing
                                color: versionRow.selected ? Kirigami.Theme.highlightColor
                                       : (versionHover.hovered ? Kirigami.Theme.backgroundColor : "transparent")
                                objectName: versionRow.isHeader ? "versionInstallPartition-" + versionRow.partition : "versionInstallVersion-" + versionRow.versionId
                                Accessible.role: versionRow.isHeader ? Accessible.Button : Accessible.ListItem
                                Accessible.name: versionRow.isHeader
                                    ? (versionRow.label + "，" + versionRow.count + " 个版本，" + (versionRow.expanded ? "已展开" : "已折叠"))
                                    : (versionRow.versionId + "，" + versionRow.tag + (versionRow.isLatestRelease ? "，最新正式版" : ""))
                                Accessible.selected: versionRow.selected
                                Accessible.onPressAction: {
                                    if (versionRow.isHeader) {
                                        if (panel.versionModel) panel.versionModel.toggleSection(versionRow.partition)
                                    } else {
                                        panel.chooseVersion(versionRow.versionId)
                                    }
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Kirigami.Units.smallSpacing
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    visible: versionRow.isHeader
                                    Kirigami.Icon {
                                        source: versionRow.expanded ? "arrow-down" : "arrow-right"
                                        implicitWidth: Kirigami.Units.iconSizes.small
                                        implicitHeight: Kirigami.Units.iconSizes.small
                                        color: Kirigami.Theme.textColor
                                    }
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: versionRow.label + "（" + versionRow.count + "）"
                                        font.bold: true
                                        elide: Text.ElideRight
                                        color: Kirigami.Theme.textColor
                                    }
                                }
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Kirigami.Units.smallSpacing
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    visible: !versionRow.isHeader
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: versionRow.versionId
                                        elide: Text.ElideRight
                                        color: versionRow.selected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                        font.bold: versionRow.selected
                                    }
                                    QQC2.Label {
                                        visible: versionRow.isLatestRelease
                                        text: "最新"
                                        font: Kirigami.Theme.smallFont
                                        color: versionRow.selected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.highlightColor
                                    }
                                    QQC2.Label {
                                        visible: versionRow.tag.length > 0
                                        text: versionRow.tag
                                        font: Kirigami.Theme.smallFont
                                        color: versionRow.selected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.neutralTextColor
                                    }
                                }
                                HoverHandler { id: versionHover }
                                TapHandler {
                                    enabled: !panel.ownBusy && (versionRow.isHeader || panel.editable)
                                    onTapped: {
                                        if (versionRow.isHeader) {
                                            if (panel.versionModel) panel.versionModel.toggleSection(versionRow.partition)
                                        } else {
                                            panel.chooseVersion(versionRow.versionId)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // ======== 模组加载器 ========
                ColumnLayout {
                    objectName: "versionInstallLoaderSection"
                    Layout.fillWidth: true
                    visible: panel.mode !== "optifine"
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading { level: 3; text: "模组加载器"; color: Kirigami.Theme.textColor }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "选择「原版」表示不安装加载器；加载器与所选游戏版本、OptiFine 的兼容性由版本管理核对。"
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: Kirigami.Units.smallSpacing
                        rowSpacing: Kirigami.Units.smallSpacing
                        QQC2.Label { text: "加载器族"; color: Kirigami.Theme.textColor }
                        QQC2.ComboBox {
                            id: loaderFamilyCombo
                            objectName: "versionInstallLoaderFamilyCombo"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            model: panel.loaderFamilies
                            textRole: "name"
                            currentIndex: panel.loaderFamilyIndex()
                            enabled: panel.ctrl !== null && !panel.busy && panel.editable && !panel.loadersLoading
                            onActivated: panel.chooseFamily(currentIndex)
                        }
                        QQC2.Label { text: "构建"; color: Kirigami.Theme.textColor }
                        QQC2.ComboBox {
                            id: loaderBuildCombo
                            objectName: "versionInstallLoaderBuildCombo"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            model: panel.loaderEntries
                            textRole: "label"
                            currentIndex: panel.loaderBuildIndex()
                            enabled: panel.ctrl !== null && !panel.busy && panel.editable && !panel.loadersLoading && panel.loaderEntries.length > 0
                            onActivated: panel.chooseBuild(currentIndex)
                        }
                    }
                    QQC2.Label {
                        objectName: "versionInstallLoaderStatusLabel"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: panel.loaderErrorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                        text: panel.loaderErrorText.length > 0 ? panel.loaderErrorText : panel.loaderStatusText
                    }
                }

                // ======== OptiFine ========
                ColumnLayout {
                    objectName: "versionInstallOptiFineSection"
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading { level: 3; text: "OptiFine"; color: Kirigami.Theme.textColor }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "OptiFine 需要对应发行版的本地安装包（从官网下载）；选择发行版后指定本地安装包，或选择「不安装 OptiFine」。"
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: Kirigami.Units.smallSpacing
                        rowSpacing: Kirigami.Units.smallSpacing
                        QQC2.Label { text: "OptiFine 版本"; color: Kirigami.Theme.textColor }
                        QQC2.ComboBox {
                            id: optiFineCombo
                            objectName: "versionInstallOptiFineCombo"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            model: panel.optiFineOptions
                            textRole: "label"
                            currentIndex: panel.optiFineIndex()
                            enabled: panel.ctrl !== null && !panel.busy && panel.editable && !panel.optiFineLoading
                            onActivated: panel.chooseOptiFine(currentIndex)
                        }
                        QQC2.Label { text: "本地安装包"; color: Kirigami.Theme.textColor }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            QQC2.Label {
                                objectName: "versionInstallOptiFinePackagePathLabel"
                                Layout.fillWidth: true
                                text: panel.optiFinePackagePath.length > 0 ? panel.optiFinePackagePath : "尚未选择本地安装包"
                                elide: Text.ElideMiddle
                                font: Kirigami.Theme.smallFont
                                color: panel.optiFinePackagePath.length > 0 ? Kirigami.Theme.textColor : Kirigami.Theme.neutralTextColor
                            }
                            QQC2.Button {
                                objectName: "versionInstallOptiFinePackageButton"
                                text: panel.optiFinePackagePath.length > 0 ? "更换本地安装包…" : "选择本地安装包…"
                                enabled: panel.ctrl !== null && !panel.busy && panel.editable && panel.optiFineEnabled
                                onClicked: optiFineFileDialog.open()
                            }
                            QQC2.Button {
                                objectName: "versionInstallOptiFineClearButton"
                                text: "清除"
                                visible: panel.optiFinePackagePath.length > 0
                                enabled: panel.ctrl !== null && !panel.busy && panel.editable
                                onClicked: panel.clearOptiFinePackage()
                            }
                        }
                    }
                    QQC2.Label {
                        objectName: "versionInstallOptiFineStatusLabel"
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: panel.optiFinePackageProblem.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                        text: {
                            if (panel.optiFinePackageProblem.length > 0) return panel.optiFinePackageProblem
                            if (panel.optiFinePackageMessage.length > 0) return panel.optiFinePackageMessage
                            return panel.optiFineStatus
                        }
                    }
                    QQC2.Label {
                        objectName: "versionInstallOptiFineGuidanceLabel"
                        Layout.fillWidth: true
                        visible: panel.optiFineEnabled && panel.optiFineGuidance.length > 0
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: panel.optiFineGuidance
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: panel.optiFineEnabled && panel.optiFinePageUrl.length > 0
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Label {
                            text: "官方下载页";
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            objectName: "versionInstallOptiFineSiteUrlLabel"
                            Layout.fillWidth: true
                            text: panel.optiFinePageUrl
                            wrapMode: Text.WrapAnywhere
                            color: Kirigami.Theme.highlightColor
                            font: Kirigami.Theme.smallFont
                        }
                        QQC2.Button {
                            objectName: "versionInstallOptiFineSiteButton"
                            text: "打开官网"
                            icon.name: "internet-web-browser"
                            enabled: panel.optiFinePageUrl.length > 0
                            onClicked: Qt.openUrlExternally(panel.optiFinePageUrl)
                        }
                    }
                }
            }
        }

        // ---- 底部：状态/提示 + 取消/应用 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                objectName: "versionInstallStatusLabel"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font: Kirigami.Theme.smallFont
                color: (panel.displayError.length > 0 || panel.blockReason.length > 0) ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                text: {
                    if (panel.blockReason.length > 0) return panel.blockReason
                    if (panel.localNotice.length > 0) return panel.localNotice
                    if (panel.managerStatus.length > 0) return panel.managerStatus
                    if (panel.applyEnabled) return "选择完成后点击「安装并应用」；仅在点击后才会下载并切换。"
                    return panel.applyDisabledReason
                }
            }
            QQC2.Button {
                objectName: "versionInstallApplyButton"
                text: panel.ownBusy ? "正在应用…" : "安装并应用"
                icon.name: "dialog-ok-apply"
                highlighted: true
                enabled: panel.applyEnabled
                onClicked: panel.applyInstall()
                QQC2.ToolTip.visible: applyHover.hovered && !panel.applyEnabled
                QQC2.ToolTip.text: panel.applyDisabledReason
                HoverHandler { id: applyHover }
            }
        }
    }

    // 选择本地 OptiFine 安装包（路径交给 versionInstaller 校验；结果见 packageMessage/problem）。
    FileDialog {
        id: optiFineFileDialog
        objectName: "versionInstallOptiFinePackageDialog"
        title: "选择 OptiFine 本地安装包"
        fileMode: FileDialog.OpenFile
        nameFilters: ["OptiFine 安装包 (*.jar)", "所有文件 (*)"]
        onAccepted: {
            if (!panel.editable) {
                panel.localNotice = panel.blockReason
                return
            }
            if (panel.ctrl && typeof panel.ctrl.selectOptiFinePackage === "function")
                panel.ctrl.selectOptiFinePackage(panel.localPath(selectedFile))
        }
    }
}
