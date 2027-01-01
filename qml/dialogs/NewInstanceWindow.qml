import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

// 新建实例窗口：独立的 QQC2.ApplicationWindow（可同时与主窗口并存）。
// - 无必需属性；主窗口创建后设置 initialTab（"custom" 或 "pack"）并 show()，或调用 open(tab)。
// - 已打开时主窗口调用 setTab(tab) 切页；关闭时主窗口在 closing 后销毁本窗口。
// - 顶部：可更换图标、名称、分组、统一游戏位置与旧实例归并确认。
// - 下方左侧：自定义（版本表 + 加载器）/ 导入整合包（PackImportPane）/ 导入已有游戏（复用 ImportDialogLoader）。
// - 自定义安装确认后不直接调 creator.install()，而是调 packs.createInstance(name, group, icon)；
//   进度、取消与重试读取 creator / packs 状态，成功（packs.created）后自行 close()。
// - 关闭由本窗口自行 close()；仅取消本窗口发起的创建/导入/本地导入，随后由主窗口清理。
// - 共享 packs 控制器上的 busy 可能来自别的窗口（如 LQJ 导出）；进度、取消与收尾只认本窗口发起的任务。
QQC2.ApplicationWindow {
    id: win
    objectName: "newInstanceWindow"
    title: qsTrId("download.newInstance.title")
    width: 980
    height: 680
    minimumWidth: 720
    minimumHeight: 540
    color: Kirigami.Theme.backgroundColor

    // 打开时的初始页："custom"（默认）或 "pack"。
    property string initialTab: "custom"
    // 当前页：custom / pack / import。
    property string currentTab: "custom"

    // 上下文属性（main.cpp 注入）；独立测试可不存在。
    readonly property var creatorController: (typeof creator !== "undefined" ? creator : null)
    readonly property var packsController: (typeof packs !== "undefined" ? packs : null)
    readonly property var directory: (typeof gameDirectory !== "undefined" ? gameDirectory : null)
    readonly property var instancesController: (typeof instances !== "undefined" ? instances : null)
    readonly property var importerController: (typeof importer !== "undefined" ? importer : null)

    // 表单字段（顶部共享）：图标名、名称、分组。
    property string iconName: "applications-games"
    property bool nameEdited: false
    // 本次窗口是否已在自定义页发起过安装（用于区分 packs.error 是否属于本次操作）。
    property bool installAttempted: false
    // 同步校验/守卫错误（packs.createInstance 返回 false 时的错误文案）。
    // 保存“文案工厂 + 原始动态文本”，展示为只读绑定；切换界面语言后随重译自动刷新。
    property var actionErrorSpec: null
    property string actionErrorRaw: ""
    readonly property string actionError: win.actionErrorRaw.length > 0 ? win.actionErrorRaw : (win.actionErrorSpec ? win.actionErrorSpec() : "")

    function setActionError(spec, raw) {
        win.actionErrorSpec = spec || null
        win.actionErrorRaw = raw || ""
    }
    // 首次访问后保留的标签页 Loader，避免切换时丢失整合包预览的页面状态。
    property bool packTabVisited: false
    property bool importTabVisited: false
    property bool _prepared: false

    // 共享控制器（packs/creator/importer）上的 busy 可能来自别的窗口；以下只描述本窗口发起的任务。
    // ownCreate：本窗口自定义页启动的创建；createAwaitingCreated：创建已成功结束、等待 packs.created 收尾。
    // createError：本窗口创建失败/取消时的错误快照，避免读到别的任务覆盖后的 packs.error。
    property bool ownCreate: false
    property bool createAwaitingCreated: false
    property string createError: ""
    // 整合包页：本次 busy 是否由本窗口面板发起（_packTaskOurs），以及是否为本窗口的导入（_packImportOurs）。
    property bool _packTaskOurs: false
    property bool _packImportOurs: false
    property string packError: ""
    // 本窗口导入对话框发起的本地导入（复用 ImportDialogLoader）。
    property bool ownLocalImport: false
    property bool localImportSucceeded: false
    property var packPane: null

    readonly property var iconChoices: [
        { icon: "applications-games", label: qsTrId("download.newInstance.icon.game") },
        { icon: "package-x-generic", label: qsTrId("download.newInstance.icon.modpack") },
        { icon: "starred", label: qsTrId("download.newInstance.icon.favorite") },
        { icon: "emblem-favorite", label: qsTrId("download.newInstance.icon.like") },
        { icon: "folder-games", label: qsTrId("download.newInstance.icon.folder") },
        { icon: "input-gaming", label: qsTrId("download.newInstance.icon.gamepad") },
        { icon: "applications-education", label: qsTrId("download.newInstance.icon.education") },
        { icon: "media-playback-start", label: qsTrId("download.newInstance.icon.launch") },
        { icon: "preferences-system", label: qsTrId("download.newInstance.icon.setting") },
        { icon: "applications-internet", label: qsTrId("download.newInstance.icon.network") }
    ]

    readonly property bool packBusy: win.packsController ? win.packsController.busy === true : false
    readonly property bool creatorInstalling: win.creatorController ? win.creatorController.installing === true : false
    readonly property bool dirBusy: win.directory ? win.directory.busy === true : false
    readonly property bool importing: win.importerController ? win.importerController.importing === true : false
    // 本窗口整合包面板是否正在执行自己发起的 inspect/import（PackImportPane.ownTask）。
    readonly property bool ownPackTask: win.packPane !== null && win.packPane !== undefined
                                        && String(win.packPane.ownTask || "") !== ""
    // 自定义页的安装正在进行（进度/取消/重试只针对本次创建的安装；别的窗口占用 packs 不算）。
    readonly property bool creationRunning: win.currentTab === "custom" && win.installAttempted
                                               && win.ownCreate && (win.packBusy || win.creatorInstalling)
    // 整合包页正在读取/导入（仅本窗口面板发起；别的窗口任务由 PackImportPane 自己提示）。
    readonly property bool packTabBusy: win.currentTab === "pack" && win._packTaskOurs && win.packBusy
    // 任何会写入实例/目录/源文件的任务进行中：禁用导航与表单。
    readonly property bool busy: win.packBusy || win.creatorInstalling || win.dirBusy || win.importing

    // 自定义页错误：仅显示本次发起安装后的错误（避免带上整合包页的旧错误）。
    readonly property string customError: {
        if (win.actionError !== "")
            return win.actionError
        if (!win.installAttempted || win.creationRunning)
            return ""
        // 只显示本次创建结束时快照的错误，后续别的任务改写 packs.error 不会串进来。
        return win.createError
    }
    readonly property bool customCancelled: win.creatorController
                                               && win.creatorController.installState === "cancelled"
    readonly property bool customFailed: win.installAttempted && !win.creationRunning && win.customError !== ""

    // 进度说明：仅运行中显示（状态栏）。
    readonly property string progressLine: {
        if (win.creationRunning) {
            var parts = []
            if (win.packsController && (win.packsController.status || "") !== "")
                parts.push(win.packsController.status)
            if (win.creatorController) {
                var progress = win.creatorController.progressText || ""
                if (progress !== "" && parts.indexOf(progress) < 0)
                    parts.push(progress)
            }
            return parts.join(" · ")
        }
        if (win.packTabBusy) {
            var packStatus = win.packsController ? (win.packsController.status || "") : ""
            return packStatus !== "" ? packStatus : qsTrId("download.newInstance.pack.busy")
        }
        return ""
    }
    // 错误说明（自定义安装失败/取消，或整合包页的错误）。
    readonly property string errorText: {
        if (win.currentTab === "custom")
            return win.customError
        if (win.currentTab === "pack")
            return win.packTabBusy ? "" : win.packError
        return ""
    }
    readonly property color errorColor: (win.currentTab === "custom" && win.customCancelled)
                                         ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.negativeTextColor
    readonly property real progressValue: {
        if (win.currentTab === "custom" && win.creatorController) {
            var value = win.creatorController.progressValue
            return (typeof value === "number" && isFinite(value)) ? Math.max(0, Math.min(1, value)) : 0
        }
        if (win.packsController) {
            var fraction = win.packsController.progress
            return (typeof fraction === "number" && isFinite(fraction) && fraction >= 0)
                    ? Math.max(0, Math.min(1, fraction)) : 0
        }
        return 0
    }

    signal instanceCreated(string id)

    // ---- 打开、页签与准备 ----
    // 主窗口创建本窗口后调用：设置初始页、准备表单并显示。
    function open(tab) {
        var initial = tab === "pack" ? "pack" : (tab === "custom" ? "custom" : win.initialTab)
        win.initialTab = initial
        win._prepared = false
        win.prepare()
        win.show()
        win.raise()
    }

    // 窗口已打开时切换页签（主窗口切页入口）；忙碌中忽略。
    function setTab(tab) {
        var target = tab === "pack" ? "pack" : "custom"
        win.initialTab = target
        if (!win.visible) {
            win._prepared = false
            return
        }
        if (win.busy)
            return
        if (win.currentTab !== target) {
            win.switchTab(target)
        } else if (target === "custom" && customLoader.item) {
            customLoader.item.prepare()
        }
    }

    function prepare() {
        if (win._prepared)
            return
        win._prepared = true
        win.installAttempted = false
        win.setActionError(null, "")
        win.createError = ""
        win.createAwaitingCreated = false
        win.ownCreate = false
        win.packError = ""
        win._packTaskOurs = false
        win._packImportOurs = false
        win.ownLocalImport = false
        win.localImportSucceeded = false
        win.packPane = null
        win.nameEdited = false
        win.iconName = "applications-games"
        nameField.text = ""
        groupField.text = ""
        win.packTabVisited = false
        win.importTabVisited = false
        win.currentTab = win.initialTab === "pack" ? "pack" : "custom"
        if (win.packsController && !win.packsController.busy && typeof win.packsController.reset === "function")
            win.packsController.reset()
        if (win.currentTab === "pack") {
            win.packTabVisited = true
        } else {
            win.startCustomCatalog()
        }
    }

    function startCustomCatalog() {
        if (!win.creatorController)
            return
        if (win.creatorController.catalogLoaded !== true && win.creatorController.catalogLoading !== true)
            win.creatorController.loadCatalog()
    }

    onVisibleChanged: {
        if (win.visible) {
            win.prepare()
        } else {
            win._prepared = false
        }
    }
    Component.onCompleted: if (win.visible) win.prepare()

    onInitialTabChanged: {
        if (!win.visible || win.busy)
            return
        var tab = win.initialTab === "pack" ? "pack" : "custom"
        if (win.currentTab !== tab)
            win.switchTab(tab)
    }

    // 关闭时只取消本窗口发起的任务；别的窗口的 LQJ 导出/本地导入等共享任务不受影响。
    // 关闭本身不等待：取消是异步的，主窗口在 closing 后销毁本窗口。
    onClosing: function(close) {
        if (win.ownCreate) {
            // 自定义创建：先清掉本窗口归属，取消后晚到的失败/取消状态不再被认领。
            win.ownCreate = false
            win.createAwaitingCreated = false
            win._packTaskOurs = false
            win._packImportOurs = false
            if (win.packBusy && win.packsController && typeof win.packsController.cancel === "function")
                win.packsController.cancel()
            if (win.creatorInstalling && win.creatorController && typeof win.creatorController.cancel === "function")
                win.creatorController.cancel()
        }
        if (win._packTaskOurs && win.packBusy) {
            // 本窗口面板的检查/导入：经面板取消一次；清掉 ownTask 后，PackImportPane 销毁时不会重复取消同一任务。
            var pane = win.packPane
            win._packTaskOurs = false
            win._packImportOurs = false
            if (pane && typeof pane.cancelOperation === "function") {
                pane.cancelOperation()
                // 已由本窗口经面板取消：清掉面板的任务归属，避免销毁或重新打开时重复取消同一任务。
                pane.ownTask = ""
                if (pane.ownImport !== undefined)
                    pane.ownImport = false
                if (pane.cancelRequested !== undefined)
                    pane.cancelRequested = false
            } else if (win.packsController && typeof win.packsController.cancel === "function") {
                win.packsController.cancel()
            }
        }
        if (win.ownLocalImport && win.importing) {
            // 本窗口导入对话框发起的本地导入：只取消本次；别的页面的导入不在此列。
            win.ownLocalImport = false
            win.localImportSucceeded = false
            if (win.importerController && typeof win.importerController.cancelImport === "function")
                win.importerController.cancelImport()
        }
    }

    // ---- 导航与页签 ----
    function switchTab(tab) {
        if (win.busy)
            return
        if (tab === "import") {
            win.installAttempted = false
            win.setActionError(null, "")
            win.createError = ""
            win.createAwaitingCreated = false
            win.importTabVisited = true
            win.currentTab = "import"
            win.openImportDialog()
            return
        }
        if (tab !== "custom" && tab !== "pack")
            return
        if (win.currentTab === tab) {
            if (tab === "custom" && customLoader.item)
                customLoader.item.prepare()
            return
        }
        win.installAttempted = false
        win.setActionError(null, "")
        win.createError = ""
        win.createAwaitingCreated = false
        win.currentTab = tab
        if (tab === "custom") {
            win.startCustomCatalog()
        } else {
            win.packTabVisited = true
        }
    }

    // ---- 顶部表单 ----
    function applySuggestion(suggestedName, suggestedIcon) {
        if (suggestedName && String(suggestedName).length > 0) {
            nameField.text = String(suggestedName).slice(0, 48)
            win.nameEdited = true
            win.setActionError(null, "")
        }
        if (suggestedIcon && String(suggestedIcon).length > 0)
            win.iconName = String(suggestedIcon)
    }

    // 用户修改名称/分组/图标后收起上一次的校验或失败提示；再次点「确定」时由 packs 重新校验。
    function clearStaleError() {
        win.setActionError(null, "")
        win.createError = ""
        if (win.installAttempted && !win.busy && !win.ownCreate)
            win.installAttempted = false
    }

    function openDirectoryDialog() {
        if (!win.directory || win.directory.busy || win.busy)
            return
        if (directoryLoader.item && directoryLoader.popup) {
            directoryLoader.popup.open()
            return
        }
        directoryLoader.active = true
    }

    // ---- 自定义安装：统一经 packs.createInstance 启动，进度/取消/重试读 creator 与 packs ----
    function confirmCreate() {
        win.setActionError(null, "")
        win.createError = ""
        win.createAwaitingCreated = false
        win.installAttempted = true
        if (!win.packsController) {
            win.setActionError(function() { return qsTrId("download.newInstance.error.packsUnavailable") })
            return
        }
        if (!win.creatorController) {
            win.setActionError(function() { return qsTrId("download.newInstance.error.downloadUnavailable") })
            return
        }
        // 共享 packs 正被别的窗口的任务占用（如 LQJ 导出、另一处导入）：不误当成本窗口的创建，
        // 不进入进度/取消态，也不去取消它；等它结束后可重试。
        if (win.packsController.busy) {
            win.setActionError(function() { return qsTrId("download.newInstance.error.otherTask") })
            return
        }
        // 名称/分组/图标交给 packs 统一校验与存储（createInstance 返回 false 时 packs.error 即原因）。
        // 先标记为本窗口发起：createInstance 可能同步发出 busyChanged(true)。
        win.ownCreate = true
        var started = win.packsController.createInstance(nameField.text.trim(), groupField.text.trim(), win.iconName)
        if (!started) {
            win.ownCreate = false
            win.createAwaitingCreated = false
            var reason = win.packsController.error || ""
            if (reason === "" && win.creatorController.installError)
                reason = win.creatorController.installError
            if (reason === "" && win.creatorController.installBlockedReason)
                reason = win.creatorController.installBlockedReason
            win.setActionError(reason !== "" ? null : function() { return qsTrId("download.newInstance.error.cannotStart") }, reason)
        }
    }

    // packs 共享控制器 busy 变化：只记录/收尾本窗口发起的创建或整合包任务，别的窗口任务一律不认领。
    function handlePacksBusyChanged() {
        if (!win.packsController)
            return
        if (win.packsController.busy === true) {
            win.createAwaitingCreated = false
            win.packError = ""
            // 整合包面板在调用控制器前已设置 ownTask，且同一时刻只有一个任务，可据此判断归属。
            win._packTaskOurs = win.currentTab === "pack" && win.ownPackTask
            win._packImportOurs = win._packTaskOurs && String((win.packPane && win.packPane.ownTask) || "") === "import"
            return
        }
        var err = String(win.packsController.error || "")
        if (win._packTaskOurs) {
            win._packTaskOurs = false
            win.packError = err
        }
        if (win._packImportOurs && err.length > 0)
            win._packImportOurs = false
        if (win.ownCreate) {
            win.ownCreate = false
            if (err.length > 0)
                win.createError = err
            else
                win.createAwaitingCreated = true
        }
    }

    function acceptAndClose() {
        win.installAttempted = false
        win.setActionError(null, "")
        win.createError = ""
        win.createAwaitingCreated = false
        win.ownCreate = false
        win._packImportOurs = false
        win.ownLocalImport = false
        win.localImportSucceeded = false
        win.close()
    }

    // ---- 导入已有游戏（复用 ImportDialogLoader） ----
    function openImportDialog() {
        // ImportDialog 关闭时会取消在途导入；别的页面正在导入时不打开，避免关窗时误取消。
        if (win.importerController && win.importerController.importing === true)
            return
        win.localImportSucceeded = false
        if (!importDialogLoader.item) {
            importDialogLoader.active = true
            return
        }
        importDialogLoader.item.open()
    }

    function importDialogVisible() {
        return importDialogLoader.item !== null && importDialogLoader.item !== undefined
                && importDialogLoader.item.popup !== null && importDialogLoader.item.popup !== undefined
                && importDialogLoader.item.popup.visible === true
    }

    // 只有本窗口导入对话框正在导入时，才把这次本地导入算作本窗口发起的。
    function handleImporterImportingChanged() {
        if (!win.importerController || win.importerController.importing !== true)
            return
        if (win.importDialogVisible())
            win.ownLocalImport = true
    }

    function handleImporterImportFinished(ok) {
        if (!win.ownLocalImport)
            return
        win.ownLocalImport = false
        win.localImportSucceeded = ok === true
    }

    // ---- 导入整合包（PackImportPane 契约：instanceName/groupName/iconName + suggested/completed） ----
    function bindPackPane(pane) {
        win.packPane = pane || null
        if (!pane)
            return
        pane.instanceName = Qt.binding(function() { return nameField.text })
        pane.groupName = Qt.binding(function() { return groupField.text })
        pane.iconName = Qt.binding(function() { return win.iconName })
        if (pane.suggested && pane.suggested.connect) {
            pane.suggested.connect(function(suggestedName, suggestedIcon) {
                win.applySuggestion(suggestedName, suggestedIcon)
            })
        }
        if (pane.completed && pane.completed.connect) {
            pane.completed.connect(function() {
                // PackImportPane 收到任意 packs.imported 都会发 completed；只认本窗口发起的导入。
                // 直接调用 completed()（无 importedInstanceId）保持原有收尾行为。
                var paneId = pane.importedInstanceId ? String(pane.importedInstanceId) : ""
                if (paneId.length > 0 && !win._packImportOurs)
                    return
                win.acceptAndClose()
            })
        }
    }

    // 共享 packs 控制器的 created/imported/busy 都可能来自别的窗口：只认本窗口发起的任务。
    // 本窗口整合包导入由 PackImportPane.handleImported 发 completed() 收尾，这里兜底 onImported。
    Connections {
        target: win.packsController
        function onBusyChanged() { win.handlePacksBusyChanged() }
        function onCreated(id) {
            // 只认本窗口创建成功后的 created；别的窗口/后台创建不关闭本窗口。
            if (!win.createAwaitingCreated)
                return
            win.createAwaitingCreated = false
            win.instanceCreated(id)
            win.acceptAndClose()
        }
        function onImported(id) {
            // 只认本窗口整合包面板发起的导入；别的窗口导入完成不关闭本窗口。
            if (!win._packImportOurs)
                return
            win._packImportOurs = false
            win.acceptAndClose()
        }
    }

    // ---- 界面 ----
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // 顶部：图标、名称、分组、统一游戏位置与归并入口。
        Rectangle {
            Layout.fillWidth: true
            color: Kirigami.Theme.alternateBackgroundColor
            radius: Kirigami.Units.cornerRadius
            implicitHeight: headerColumn.implicitHeight + Kirigami.Units.largeSpacing * 2

            ColumnLayout {
                id: headerColumn
                anchors.fill: parent
                anchors.margins: Kirigami.Units.largeSpacing
                spacing: Kirigami.Units.mediumSpacing

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.mediumSpacing

                    // 可更换图标：点击弹出图标选择。
                    QQC2.Button {
                        id: iconButton
                        objectName: "newInstanceIconButton"
                        implicitWidth: Kirigami.Units.gridUnit * 3.1
                        implicitHeight: Kirigami.Units.gridUnit * 3.1
                        enabled: !win.busy
                        icon.name: win.iconName
                        icon.width: Kirigami.Units.iconSizes.large
                        icon.height: Kirigami.Units.iconSizes.large
                        Accessible.name: qsTrId("download.newInstance.icon.a11y").arg(win.iconName)
                        QQC2.ToolTip.visible: iconHover.hovered
                        QQC2.ToolTip.text: qsTrId("download.newInstance.icon.tooltip")
                        HoverHandler { id: iconHover }
                        onClicked: iconPopup.open()
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 4
                        columnSpacing: Kirigami.Units.smallSpacing
                        rowSpacing: Kirigami.Units.smallSpacing

                        QQC2.Label {
                            text: qsTrId("download.newInstance.name")
                            font.bold: true
                            color: Kirigami.Theme.textColor
                            Layout.alignment: Qt.AlignVCenter
                        }
                        QQC2.TextField {
                            id: nameField
                            objectName: "newInstanceNameField"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            enabled: !win.busy
                            placeholderText: qsTrId("download.newInstance.name.placeholder")
                            maximumLength: 48
                            selectByMouse: true
                            Accessible.name: qsTrId("download.newInstance.name.a11y")
                            onTextEdited: {
                                win.nameEdited = true
                                win.clearStaleError()
                            }
                        }
                        QQC2.Label {
                            text: qsTrId("download.newInstance.group")
                            font.bold: true
                            color: Kirigami.Theme.textColor
                            Layout.alignment: Qt.AlignVCenter
                        }
                        QQC2.TextField {
                            id: groupField
                            objectName: "newInstanceGroupField"
                            Layout.preferredWidth: Kirigami.Units.gridUnit * 11
                            Layout.minimumWidth: Kirigami.Units.gridUnit * 7
                            enabled: !win.busy
                            placeholderText: qsTrId("download.newInstance.group.placeholder")
                            selectByMouse: true
                            Accessible.name: qsTrId("download.newInstance.group")
                            onTextEdited: win.clearStaleError()
                        }
                    }
                }

                // 统一游戏位置与已有迁移确认入口。
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        text: qsTrId("download.newInstance.gameDir")
                        font.bold: true
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        id: gameDirLabel
                        objectName: "newInstanceGameDirectory"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        elide: Text.ElideMiddle
                        textFormat: Text.PlainText
                        text: win.directory ? win.directory.path : qsTrId("download.newInstance.gameDir.unconfigured")
                        color: win.directory && (win.directory.error || "") !== ""
                               ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.textColor
                        HoverHandler { id: dirHover }
                        QQC2.ToolTip.visible: truncated && dirHover.hovered
                        QQC2.ToolTip.text: gameDirLabel.text
                    }
                    QQC2.Button {
                        objectName: "newInstanceChangeDirectoryButton"
                        icon.name: "folder-open"
                        text: win.directory && win.directory.needsMigration ? qsTrId("download.newInstance.gameDir.merge") : qsTrId("download.newInstance.gameDir.change")
                        enabled: win.directory !== null && !win.dirBusy && !win.busy
                        onClicked: win.openDirectoryDialog()
                    }
                }
                QQC2.Label {
                    objectName: "newInstanceGameDirectoryHint"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: text.length > 0
                    text: {
                        if (!win.directory)
                            return qsTrId("download.newInstance.gameDir.error.unconfigured")
                        if ((win.directory.error || "") !== "")
                            return qsTrId("download.newInstance.gameDir.error.unavailable").arg(win.directory.error)
                        if (win.directory.needsMigration)
                            return qsTrId("download.newInstance.gameDir.hint.migration")
                        return qsTrId("download.newInstance.gameDir.hint.normal")
                    }
                    color: win.directory && (win.directory.error || "") !== ""
                           ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                    font.pointSize: Kirigami.Theme.smallFont.pointSize
                }
            }
        }

        // 下方：左侧导航 + 右侧当前页。
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Kirigami.Units.largeSpacing

            ColumnLayout {
                Layout.preferredWidth: Kirigami.Units.gridUnit * 10
                Layout.maximumWidth: Kirigami.Units.gridUnit * 11
                Layout.fillHeight: true
                spacing: Kirigami.Units.smallSpacing

                QQC2.Button {
                    objectName: "newInstanceTabCustom"
                    Layout.fillWidth: true
                    text: qsTrId("download.newInstance.tab.custom")
                    icon.name: "applications-games"
                    highlighted: win.currentTab === "custom"
                    enabled: !win.busy
                    Accessible.name: qsTrId("download.newInstance.tab.custom.a11y")
                    onClicked: win.switchTab("custom")
                }
                QQC2.Button {
                    objectName: "newInstanceTabPack"
                    Layout.fillWidth: true
                    text: qsTrId("download.newInstance.tab.pack")
                    icon.name: "package-x-generic"
                    highlighted: win.currentTab === "pack"
                    enabled: !win.busy
                    Accessible.name: qsTrId("download.newInstance.tab.pack")
                    onClicked: win.switchTab("pack")
                }
                QQC2.Button {
                    objectName: "newInstanceTabImport"
                    Layout.fillWidth: true
                    text: qsTrId("download.newInstance.tab.import")
                    icon.name: "folder-open"
                    highlighted: win.currentTab === "import"
                    enabled: !win.busy
                    Accessible.name: qsTrId("download.newInstance.tab.import")
                    onClicked: win.switchTab("import")
                }
                Item { Layout.fillHeight: true }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTrId("download.newInstance.tabs.note")
                    color: Kirigami.Theme.neutralTextColor
                    font.pointSize: Kirigami.Theme.smallFont.pointSize
                }
            }

            // 懒加载：各页仅在首次访问时创建；自定义页离开后卸载，再回来时重置过滤。
            StackLayout {
                id: tabStack
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: win.currentTab === "pack" ? 1 : (win.currentTab === "import" ? 2 : 0)

                Loader {
                    id: customLoader
                    objectName: "newInstanceCustomLoader"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    active: win.currentTab === "custom"
                    sourceComponent: customTabComponent
                    onLoaded: if (item && item.prepare) item.prepare()
                }

                Loader {
                    id: packLoader
                    objectName: "newInstancePackLoader"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    active: win.packTabVisited
                    sourceComponent: packTabComponent
                }

                Loader {
                    id: importLoader
                    objectName: "newInstanceImportLoader"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    active: win.importTabVisited
                    sourceComponent: importTabComponent
                }
            }
        }

        // 底部：进度条 + 状态行 + 错误行 + 取消/确定（重试）。
        ColumnLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing

            QQC2.ProgressBar {
                objectName: "newInstanceProgressBar"
                Layout.fillWidth: true
                visible: win.creationRunning || win.packTabBusy
                indeterminate: win.progressValue <= 0
                value: win.progressValue
            }

            QQC2.Label {
                objectName: "newInstanceStatusText"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: text.length > 0
                text: win.progressLine
                color: Kirigami.Theme.neutralTextColor
            }
            QQC2.Label {
                objectName: "newInstanceErrorLabel"
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: text.length > 0
                text: win.errorText
                color: win.errorColor
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                Item { Layout.fillWidth: true }

                QQC2.Button {
                    objectName: "newInstanceCancelButton"
                    text: (win.creationRunning || win.packTabBusy) ? qsTrId("download.newInstance.cancelTask") : qsTrId("download.common.cancel")
                    enabled: !win.dirBusy
                    onClicked: {
                        // 只取消本窗口发起的任务；别的窗口在忙时此按钮是「取消」并正常关闭本窗口。
                        if (win.creationRunning || win.packTabBusy) {
                            if (win.packsController)
                                win.packsController.cancel()
                        } else {
                            win.close()
                        }
                    }
                }
                QQC2.Button {
                    objectName: "createInstanceConfirmButton"
                    visible: win.currentTab === "custom"
                    highlighted: true
                    text: win.customFailed ? qsTrId("download.common.retry") : qsTrId("download.newInstance.confirm")
                    enabled: !win.busy && win.packsController !== null && win.creatorController !== null
                    onClicked: win.confirmCreate()
                }
            }
        }
    }

    // ---- 图标选择弹窗 ----
    QQC2.Popup {
        id: iconPopup
        objectName: "newInstanceIconPopup"
        parent: iconButton
        x: 0
        y: iconButton.height + Kirigami.Units.smallSpacing
        padding: Kirigami.Units.mediumSpacing
        modal: false
        closePolicy: QQC2.Popup.CloseOnEscape | QQC2.Popup.CloseOnPressOutside

        contentItem: ColumnLayout {
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                text: qsTrId("download.newInstance.icon.choose")
                font.bold: true
                color: Kirigami.Theme.textColor
            }
            GridLayout {
                columns: 5
                rowSpacing: Kirigami.Units.smallSpacing
                columnSpacing: Kirigami.Units.smallSpacing
                Repeater {
                    model: win.iconChoices
                    delegate: QQC2.ToolButton {
                        id: choiceButton
                        required property var modelData
                        objectName: "newInstanceIconChoice_" + choiceButton.modelData.icon
                        implicitWidth: Kirigami.Units.gridUnit * 2.8
                        implicitHeight: Kirigami.Units.gridUnit * 2.8
                        icon.name: choiceButton.modelData.icon
                        icon.width: Kirigami.Units.iconSizes.medium
                        icon.height: Kirigami.Units.iconSizes.medium
                        checkable: true
                        checked: win.iconName === choiceButton.modelData.icon
                        Accessible.name: choiceButton.modelData.label
                        QQC2.ToolTip.visible: choiceHover.hovered
                        QQC2.ToolTip.text: choiceButton.modelData.label
                        HoverHandler { id: choiceHover }
                        onClicked: {
                            win.iconName = choiceButton.modelData.icon
                            win.clearStaleError()
                            iconPopup.close()
                        }
                    }
                }
            }
            QQC2.Label {
                text: qsTrId("download.newInstance.icon.current").arg(win.iconName)
                color: Kirigami.Theme.neutralTextColor
                font.pointSize: Kirigami.Theme.smallFont.pointSize
            }
        }
    }

    // ---- 游戏目录更改/归并确认：复用主窗口同一个 GameDirectoryDialog（惰性创建） ----
    Loader {
        id: directoryLoader
        objectName: "newInstanceDirectoryDialogLoader"
        active: false
        source: "../GameDirectoryDialog.qml"
        readonly property QQC2.Dialog popup: item as QQC2.Dialog
        onLoaded: if (item) item.open()
        function releaseClosed() {
            if (popup && !popup.visible && !(win.directory && win.directory.busy))
                active = false
        }
        Connections {
            target: directoryLoader.item
            function onClosed() { Qt.callLater(directoryLoader.releaseClosed) }
        }
    }

    // ---- 导入已有游戏：复用 ImportDialogLoader（仅在首次进入导入页时创建） ----
    Loader {
        id: importDialogLoader
        objectName: "newInstanceImportDialogLoader"
        active: false
        sourceComponent: Component {
            ImportDialogLoader {
                instancesController: win.instancesController
            }
        }
        onLoaded: if (item) item.open()
    }
    Connections {
        target: importDialogLoader.item ? importDialogLoader.item.popup : null
        function onClosed() {
            // 只有本窗口导入对话框发起的成功导入才自动关闭；别的页面导入完成时保持打开。
            if (win.localImportSucceeded) {
                win.localImportSucceeded = false
                win.acceptAndClose()
            }
        }
    }
    Connections {
        target: win.importerController
        function onImportingChanged() { win.handleImporterImportingChanged() }
        function onImportFinished(ok) { win.handleImporterImportFinished(ok) }
    }

    // ---- 自定义页组件 ----
    Component {
        id: customTabComponent
        NewInstanceVersionPanel {
            id: versionPanel
            controller: win.creatorController
            busy: win.creationRunning || win.dirBusy
        }
    }

    // ---- 导入整合包页组件：按契约接入另一代理实现的 PackImportPane ----
    Component {
        id: packTabComponent
        Item {
            id: packTab
            Loader {
                id: packPaneLoader
                objectName: "newInstancePackPaneLoader"
                anchors.fill: parent
                source: Qt.resolvedUrl("PackImportPane.qml")
                onLoaded: win.bindPackPane(item)
            }
            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width - Kirigami.Units.gridUnit * 2, Kirigami.Units.gridUnit * 26)
                spacing: Kirigami.Units.smallSpacing
                visible: packPaneLoader.status === Loader.Error
                Kirigami.Icon {
                    source: "dialog-warning"
                    implicitWidth: Kirigami.Units.iconSizes.medium
                    implicitHeight: Kirigami.Units.iconSizes.medium
                    color: Kirigami.Theme.negativeTextColor
                    Layout.alignment: Qt.AlignHCenter
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTrId("download.newInstance.pack.loadFailed")
                    color: Kirigami.Theme.negativeTextColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTrId("download.newInstance.pack.loadFailedHint")
                    color: Kirigami.Theme.neutralTextColor
                }
            }
        }
    }

    // ---- 导入已有游戏页组件：打开导入对话框的入口与说明 ----
    Component {
        id: importTabComponent
        Item {
            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width - Kirigami.Units.gridUnit * 2, Kirigami.Units.gridUnit * 26)
                spacing: Kirigami.Units.mediumSpacing
                Kirigami.Icon {
                    source: "folder-open"
                    implicitWidth: Kirigami.Units.iconSizes.huge
                    implicitHeight: Kirigami.Units.iconSizes.huge
                    color: Kirigami.Theme.textColor
                    Layout.alignment: Qt.AlignHCenter
                }
                Kirigami.Heading {
                    level: 2
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTrId("download.newInstance.tab.import")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTrId("download.newInstance.import.intro")
                    color: Kirigami.Theme.neutralTextColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    visible: win.importerController && (win.importerController.error || "") !== ""
                    text: win.importerController ? (win.importerController.error || "") : ""
                    color: Kirigami.Theme.negativeTextColor
                }
                QQC2.Button {
                    objectName: "newInstanceOpenImportButton"
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTrId("download.newInstance.import.open")
                    icon.name: "folder-open"
                    highlighted: true
                    enabled: !win.busy
                    onClicked: win.openImportDialog()
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: qsTrId("download.newInstance.import.autoCloseNote")
                    color: Kirigami.Theme.disabledTextColor
                    font.pointSize: Kirigami.Theme.smallFont.pointSize
                }
            }
        }
    }
}