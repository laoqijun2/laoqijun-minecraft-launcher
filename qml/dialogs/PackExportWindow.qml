// 导出整合包窗口：从已保存的实例生成 LQJ（.7z）。独立 QQC2.ApplicationWindow，由实例窗口按需创建
// （创建时传入 instanceId）后 show()；可自行 close()，创建者负责清理。首次显示时调用 packs.prepareExport(instanceId)
// 读取实例文件；窗口关闭/销毁时若本窗口发起的任务仍在进行则取消，不打断其他窗口的任务。
// 上下文属性 packs（PackController）。作者可编辑名称、版本、图标、描述；逐项选择哪些目录/模组放入 data，
// 对其余模组自动/手动填写来源 ID（平台限 modrinth / curseforge，项目与版本 ID 必填）写入 mods.txt。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import QtQml.Models
import org.kde.kirigami as Kirigami

QQC2.ApplicationWindow {
    id: root
    objectName: "packExportWindow"
    // 由实例窗口在创建时传入（Qt.createComponent(...).createObject(null, { instanceId: ... })）。
    required property string instanceId

    title: "导出整合包"
    visible: false
    width: 860
    height: 680
    minimumWidth: 560
    minimumHeight: 520
    color: Kirigami.Theme.backgroundColor

    property var controller: (typeof packs !== "undefined" ? packs : null)
    readonly property bool hasController: root.controller !== null && root.controller !== undefined
    readonly property bool busy: root.hasController ? root.controller.busy === true : false
    readonly property var exportInfoData: root.hasController ? (root.controller.exportInfo || ({})) : ({})
    readonly property var itemList: root.hasController ? (root.controller.exportItems || []) : []
    readonly property real progressValue: root.hasController ? Number(root.controller.progress) : -1

    // 已通过 prepareExport 取得实例信息（exportInfo 带 instanceId 且与当前窗口匹配）。
    readonly property bool infoReady: root.hasController
        && String(root.exportInfoData.instanceId || "") === String(root.instanceId || "")
        && String(root.exportInfoData.minecraft || "").trim().length > 0

    readonly property int selectedCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].selected === true)
                ++count
        }
        return count
    }
    readonly property int modCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].isMod === true)
                ++count
        }
        return count
    }
    readonly property int dirCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].isMod !== true)
                ++count
        }
        return count
    }
    // 未放入 data 且来源 ID 不完整的模组：不补全 ID 也不勾选放入 data 时导出会失败。
    readonly property int invalidUnselectedCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (entry && entry.isMod === true && entry.selected !== true && !root.idsComplete(entry))
                ++count
        }
        return count
    }
    // 未放入 data、ID 完整 -> 只写入 mods.txt 的远程模组数。
    readonly property int remoteCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (entry && entry.isMod === true && entry.selected !== true && root.idsComplete(entry))
                ++count
        }
        return count
    }
    // 未勾选且不会导出的目录 / mods 内非 .jar 文件数。
    readonly property int skippedCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].isMod !== true && list[i].selected !== true)
                ++count
        }
        return count
    }

    // 本窗口状态：prepared 表示本次显示已调用 prepareExport；ownBusy 表示当前任务由本窗口发起。
    property bool prepared: false
    property bool pendingPrepare: false
    property string ownTask: ""
    property bool ownBusy: false
    // 本窗口发起的导出已成功、等待 exported 收尾（busyChanged 会先于 exported 到达）。
    property bool ownExport: false
    property bool cancelRequested: false
    // 未提交的来源 ID 草稿：{ "行:字段": { value, base } }。控制器响应 setModIds 会刷新条目，
    // 草稿按行保留尚未提交的输入；base 记录编辑开始时的控制器值，条目被其他操作更新后草稿自动失效。
    property var idDrafts: ({})
    property string localError: ""
    property string localMessage: ""
    property bool localSuccess: false
    property string exportedPath: ""

    function loaderLabel(key) {
        var name = String(key || "").trim().toLowerCase()
        if (name === "" || name === "none") return "原版"
        if (name === "fabric") return "Fabric"
        if (name === "quilt") return "Quilt"
        if (name === "forge") return "Forge"
        if (name === "neoforge") return "NeoForge"
        if (name === "liteloader") return "LiteLoader"
        if (name === "legacyfabric") return "Legacy Fabric"
        return String(key)
    }

    // 与后端 lockedMod 一致：平台为 modrinth 或 curseforge，且项目、版本 ID 都非空，才算来源 ID 完整。
    function idsComplete(entry) {
        if (!entry)
            return false
        var platform = String(entry.platform || "").trim().toLowerCase()
        return (platform === "modrinth" || platform === "curseforge")
            && String(entry.projectId || "").trim().length > 0
            && String(entry.versionId || "").trim().length > 0
    }

    function platformChoices(entry) {
        var list = ["（选择平台）", "modrinth", "curseforge"]
        var current = String(entry && entry.platform || "").trim().toLowerCase()
        if (current.length > 0 && list.indexOf(current) < 0)
            list.push(current)
        return list
    }

    function platformIndex(entry) {
        var current = String(entry && entry.platform || "").trim().toLowerCase()
        if (current.length === 0)
            return 0
        return root.platformChoices(entry).indexOf(current)
    }

    // ---- 来源 ID 草稿：控制器 exportChanged 会刷新条目；未提交的输入按行保存在这里，避免刷新时丢值 ----
    function draftKey(index, field) {
        return String(Number(index)) + ":" + String(field)
    }

    function idValue(entry, field) {
        if (!entry)
            return ""
        var key = root.draftKey(entry.index, field)
        var current = String(entry[field] || "")
        var draft = root.idDrafts ? root.idDrafts[key] : null
        if (draft && typeof draft === "object" && String(draft.base === undefined ? "" : draft.base) === current)
            return String(draft.value === undefined ? "" : draft.value)
        return current
    }

    function setIdDraft(index, field, value, entry) {
        var key = root.draftKey(index, field)
        var base = entry ? String(entry[field] || "") : ""
        var existing = root.idDrafts ? root.idDrafts[key] : null
        if (existing && typeof existing === "object" && String(existing.base === undefined ? "" : existing.base) === base) {
            if (String(existing.value === undefined ? "" : existing.value) === String(value))
                return
            base = existing.base
        }
        var next = {}
        if (root.idDrafts) {
            for (var k in root.idDrafts)
                next[k] = root.idDrafts[k]
        }
        next[key] = { value: String(value), base: base }
        root.idDrafts = next
    }

    function clearRowDrafts(index) {
        var prefix = String(Number(index)) + ":"
        var next = {}
        var changed = false
        for (var k in root.idDrafts) {
            if (k.indexOf(prefix) === 0) {
                changed = true
                continue
            }
            next[k] = root.idDrafts[k]
        }
        if (changed)
            root.idDrafts = next
    }

    function clearAllIdDrafts() {
        if (root.idDrafts && Object.keys(root.idDrafts).length > 0)
            root.idDrafts = ({})
    }

    // 用稳定的 ListModel 承载导出条目：exportChanged 时原地更新各行而不是重置列表，
    // 不重建委托，正在输入的 TextField 保持焦点；行数以 root.itemList 为准。
    function syncModel() {
        var list = root.itemList || []
        for (var i = 0; i < list.length; ++i) {
            if (i < exportModel.count)
                exportModel.setProperty(i, "rowEntry", list[i])
            else
                exportModel.append({ "rowEntry": list[i] })
        }
        while (exportModel.count > list.length)
            exportModel.remove(exportModel.count - 1)
    }

    function itemKindLabel(entry) {
        if (!entry)
            return ""
        if (entry.isMod === true)
            return "模组"
        if (String(entry.path || "").indexOf("mods/") === 0)
            return "mods 内文件"
        return "目录"
    }

    function itemTitle(entry) {
        if (!entry)
            return ""
        var title = String(entry.title || "").trim()
        if (title.length > 0)
            return title
        var path = String(entry.path || "").trim()
        if (path.length > 0)
            return path
        return "未命名内容"
    }

    function itemStateLabel(entry) {
        if (!entry)
            return ""
        if (entry.isMod === true) {
            if (entry.selected === true)
                return "放入 data"
            return root.idsComplete(entry) ? "写入 mods.txt" : "ID 不完整"
        }
        return entry.selected === true ? "放入 data" : "不导出"
    }

    function itemStateColor(entry) {
        if (!entry)
            return Kirigami.Theme.neutralTextColor
        if (entry.isMod === true && entry.selected !== true && !root.idsComplete(entry))
            return Kirigami.Theme.negativeTextColor
        if (entry.selected === true || (entry.isMod === true && root.idsComplete(entry)))
            return Kirigami.Theme.positiveTextColor
        return Kirigami.Theme.neutralTextColor
    }

    function itemHint(entry) {
        if (!entry)
            return ""
        var inMods = String(entry.path || "").indexOf("mods/") === 0
        if (entry.isMod !== true) {
            if (entry.selected === true)
                return inMods ? "随包放入 data（不是 .jar 模组，不写入 mods.txt）。"
                             : "整个目录随包放入 data。"
            return inMods ? "未勾选：不导出这个文件。"
                         : "未勾选：不导出这个目录（按顶层一次勾选）。"
        }
        var complete = root.idsComplete(entry)
        if (entry.selected === true) {
            return complete ? "放入 data；来源 ID 完整，重新导出时会自动记住来源。"
                            : "放入 data；不写入 mods.txt，导入时直接复制文件。"
        }
        if (complete)
            return "不放入 data：写入 mods.txt，导入时按来源 ID 下载（需要联网）。"
        return "未放入 data 且来源 ID 不完整：请选择平台（modrinth / curseforge）并填写项目、版本 ID，或勾选「放入 data」。"
    }

    function itemErrorText(entry) {
        if (!entry || entry.isMod !== true)
            return ""
        var err = String(entry.error || "").trim()
        return err.length > 0 ? "识别失败：" + err : ""
    }

    function selectionHint() {
        if (!root.hasController)
            return "整合包控制器不可用，暂时无法导出。"
        if (!root.infoReady)
            return ""
        if (root.invalidUnselectedCount > 0)
            return "有 " + root.invalidUnselectedCount + " 个模组未放入 data 且来源 ID 不完整：请点「识别模组」或手动选择平台并填写项目、版本 ID，或勾选「放入 data」；否则无法导出。"
        if (root.itemList.length === 0)
            return "这个实例没有可导出的文件；导出后包内只有游戏版本与加载器信息。"
        var parts = []
        parts.push("放入 data：" + root.selectedCount + " 项")
        if (root.remoteCount > 0)
            parts.push("写入 mods.txt：" + root.remoteCount + " 个远程模组")
        if (root.skippedCount > 0)
            parts.push("不导出：" + root.skippedCount + " 项")
        return parts.join("；") + "。"
    }

    function selectionHintColor() {
        if (root.invalidUnselectedCount > 0 || !root.hasController)
            return Kirigami.Theme.negativeTextColor
        return Kirigami.Theme.neutralTextColor
    }

    function infoLine() {
        if (!root.infoReady)
            return ""
        var info = root.exportInfoData
        var parts = ["实例：" + (String(info.name || "").trim() || "未命名")]
        parts.push("游戏版本 " + String(info.minecraft || "?"))
        var loader = String(info.loader || "none")
        if (loader.length === 0 || loader === "none") {
            parts.push("加载器 原版")
        } else {
            var version = String(info.loaderVersion || "").trim()
            parts.push("加载器 " + root.loaderLabel(loader) + (version.length > 0 ? " " + version : ""))
        }
        return parts.join(" · ")
    }

    // 只展示本窗口自己的状态：控制器进度/状态仅在本次任务进行中读取，结束后快照到
    // localMessage / localError；其他窗口任务的状态、错误与结果不会出现在这里。
    function statusLine() {
        if (root.localError.length > 0)
            return root.localError
        if (root.localMessage.length > 0)
            return root.localMessage
        if (root.hasController && root.busy && root.ownTask.length > 0) {
            var err = String(root.controller.error || "")
            if (err.length > 0)
                return err
            return String(root.controller.status || "")
        }
        return ""
    }

    function statusColor() {
        if (root.localError.length > 0)
            return Kirigami.Theme.negativeTextColor
        if (root.localSuccess)
            return Kirigami.Theme.positiveTextColor
        return Kirigami.Theme.neutralTextColor
    }

    function clearFeedback() {
        root.localError = ""
        root.localMessage = ""
        root.localSuccess = false
        root.cancelRequested = false
        root.ownExport = false
        root.exportedPath = ""
    }

    // 首次显示（或重新读取）时准备导出数据；共享控制器正忙时先等待，不抢占其他窗口的任务。
    function ensurePrepared() {
        if (!root.hasController || root.prepared || !root.visible)
            return
        if (root.controller.busy) {
            root.pendingPrepare = true
            return
        }
        root.pendingPrepare = false
        root.prepared = true
        root.clearFeedback()
        root.clearAllIdDrafts()
        root.ownTask = "prepare"
        root.ownBusy = true
        var accepted = root.controller.prepareExport(root.instanceId)
        if (!root.busy) {
            root.ownBusy = false
            root.ownTask = ""
            var err = String(root.controller.error || "")
            if (err.length > 0)
                root.localError = err
            else if (!accepted)
                root.localError = "无法读取要导出的实例，请点「重新读取」重试。"
        }
    }

    // 重新读取实例（实例在外部被修改/删除，或上次读取失败时使用）。
    function reload() {
        if (!root.hasController || root.busy)
            return
        root.prepared = false
        root.pendingPrepare = false
        root.clearFeedback()
        root.clearAllIdDrafts()
        root.ensurePrepared()
    }

    // 本窗口发起的任务结束（控制器回到空闲）：在此时快照控制器结果，之后不再读取共享状态。
    function finishOwnTask() {
        var ended = root.ownTask
        var err = String(root.controller.error || "")
        var status = String(root.controller.status || "")
        var cancelled = root.cancelRequested
        if (cancelled) {
            root.localMessage = err.length > 0 ? err : "已取消。"
            root.localSuccess = false
            root.cancelRequested = false
        } else if (err.length > 0) {
            root.localError = err
            root.localSuccess = false
        } else {
            root.localMessage = status
        }
        if (ended === "prepare" || ended === "identify")
            root.clearAllIdDrafts()
        // 导出成功时 exported 紧跟 busyChanged 到达；失败/取消/其他任务都不保留导出归属。
        if (!(ended === "export" && !cancelled && err.length === 0))
            root.ownExport = false
        root.ownBusy = false
        root.ownTask = ""
    }

    function handleBusyChanged() {
        if (!root.hasController)
            return
        if (!root.busy) {
            if (root.ownTask.length > 0 || root.ownBusy)
                root.finishOwnTask()
            if (root.pendingPrepare) {
                // 延后到本轮 busyChanged 分发结束再启动本窗口任务，避免与同轮结束的其他窗口重入。
                root.pendingPrepare = false
                Qt.callLater(root.ensurePrepared)
            }
            return
        }
        // 控制器忙：本窗口没有发起任务时，这是其他窗口的任务；不显示其进度、不提供取消、不触碰控制器。
        if (root.ownTask.length === 0 && root.ownBusy) {
            root.ownBusy = false
            root.ownExport = false
            root.cancelRequested = false
        }
    }

    function cancelOperation() {
        // 只取消本窗口发起且仍在进行的任务；其他窗口的任务不归本窗口取消。
        if (!root.hasController || !root.busy || root.ownTask.length === 0)
            return
        root.localError = ""
        root.localSuccess = false
        root.cancelRequested = true
        root.localMessage = "正在取消…"
        root.controller.cancel()
    }

    function startIdentify() {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        if (!root.infoReady) {
            root.localError = "请等待实例文件读取完成后再识别模组。"
            return
        }
        root.ownTask = "identify"
        root.ownBusy = true
        var accepted = root.controller.identifyMods()
        if (!root.busy) {
            root.ownBusy = false
            root.ownTask = ""
            var err = String(root.controller.error || "")
            if (err.length > 0)
                root.localError = err
            else if (!accepted)
                root.localError = "无法开始识别模组，请稍后重试。"
        }
    }

    // 更新某个模组的来源 ID（平台统一小写；空白平台表示未选择）。
    function applyModIds(index, platform, projectId, versionId) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        var cleanPlatform = String(platform || "").trim().toLowerCase()
        if (cleanPlatform === "（选择平台）")
            cleanPlatform = ""
        var row = Number(index)
        root.controller.setModIds(row, cleanPlatform, String(projectId || "").trim(), String(versionId || "").trim())
        // 控制器已采纳本行输入：清掉本行草稿，让文本回到控制器中的规范值；其他行的未提交输入保留。
        root.clearRowDrafts(row)
    }

    function setAllExportSelected(enabled) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        var list = root.controller.exportItems || []
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (!entry || entry.selected === enabled)
                continue
            root.controller.selectExport(entry.index, enabled)
        }
    }

    // 实际开始导出：outputUrl 可以是 file:// URL（保存对话框给出）或本地绝对路径。
    function exportTo(outputUrl) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        if (!root.infoReady) {
            root.localError = "请等待实例文件读取完成后再导出。"
            return
        }
        if (root.invalidUnselectedCount > 0) {
            root.localError = "还有 " + root.invalidUnselectedCount + " 个未放入 data 的模组缺少完整来源 ID，请先补齐或勾选「放入 data」。"
            return
        }
        var url = String(outputUrl || "").trim()
        if (url.length === 0) {
            root.localError = "请先选择本地保存位置。"
            return
        }
        var info = root.controller.exportInfo || ({})
        var name = String(nameField.text || "").trim() || String(info.name || "").trim()
        if (name.length === 0) {
            root.localError = "请填写整合包名称。"
            return
        }
        var version = String(versionField.text || "").trim() || String(info.version || "").trim() || "1.0.0"
        var icon = String(iconField.text || "").trim() || String(info.icon || "").trim()
        var description = String(descriptionArea.text || "")
        root.ownTask = "export"
        root.ownBusy = true
        root.ownExport = true
        var accepted = root.controller.exportPack(url, name, icon, description, version)
        if (!root.busy) {
            root.ownBusy = false
            root.ownTask = ""
            root.ownExport = false
            var err = String(root.controller.error || "")
            if (err.length > 0)
                root.localError = err
            else if (!accepted)
                root.localError = "无法开始导出，请稍后重试。"
        }
    }

    function handleExported(path) {
        // 只收尾本窗口发起的导出；其他窗口导出的结果不写入本窗口。
        if (!root.ownExport)
            return
        root.ownExport = false
        root.ownBusy = false
        root.ownTask = ""
        root.cancelRequested = false
        root.localError = ""
        root.localSuccess = true
        root.exportedPath = String(path || "")
        root.localMessage = "已导出：" + (root.exportedPath.length > 0 ? root.exportedPath : "整合包")
    }

    Component.onCompleted: {
        root.syncModel()
        // 若创建时即 visible:true，此时可见性已确定；否则等首次 show()（onVisibleChanged）。
        root.ensurePrepared()
    }

    onItemListChanged: root.syncModel()

    onVisibleChanged: {
        if (visible) {
            root.ensurePrepared()
        } else if (root.ownTask.length > 0 && root.hasController && root.controller.busy) {
            // 被隐藏而不是关闭：只取消本窗口发起的任务，不留下无人接收的任务。
            root.ownBusy = false
            root.ownTask = ""
            root.ownExport = false
            root.cancelRequested = false
            root.controller.cancel()
        }
    }

    onClosing: function(close) {
        // 关闭时只取消本窗口发起的任务；允许关闭，由创建者销毁窗口。
        if (root.ownTask.length > 0 && root.hasController && root.controller.busy)
            root.controller.cancel()
        root.ownBusy = false
        root.ownTask = ""
        root.ownExport = false
        root.cancelRequested = false
        // 若窗口对象未被销毁而再次显示，下次显示重新读取实例。
        root.prepared = false
        root.pendingPrepare = false
    }

    Component.onDestruction: {
        if (root.ownTask.length > 0 && root.hasController && root.controller.busy)
            root.controller.cancel()
    }

    Connections {
        target: root.controller
        function onBusyChanged() { root.handleBusyChanged() }
        function onExported(path) { root.handleExported(path) }
    }

    ListModel {
        id: exportModel
        objectName: "packExportModel"
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.smallSpacing

        // ---- 标题与实例信息 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Kirigami.Heading {
                text: "导出为整合包"
                level: 2
                color: Kirigami.Theme.textColor
            }
            Item { Layout.fillWidth: true }
            QQC2.Label {
                objectName: "packExportInstanceInfo"
                visible: text.length > 0
                text: root.infoLine()
                color: Kirigami.Theme.neutralTextColor
                elide: Text.ElideMiddle
                Layout.maximumWidth: root.width * 0.62
            }
        }

        // ---- 进度 / 状态 / 取消 / 重试 ----
        QQC2.ProgressBar {
            objectName: "packExportProgressBar"
            Layout.fillWidth: true
            // 只显示本窗口自己的进度；其他窗口任务只显示等待提示。
            visible: root.busy && root.ownTask.length > 0
            indeterminate: root.progressValue < 0
            from: 0
            to: 1
            value: root.progressValue >= 0 ? Math.min(1, Math.max(0, root.progressValue)) : 0
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.statusLine().length > 0 || root.busy
            QQC2.Label {
                objectName: "packExportStatusText"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: root.statusColor()
                text: root.statusLine()
            }
            QQC2.Button {
                objectName: "packExportCancelButton"
                visible: root.busy && root.ownTask.length > 0
                enabled: root.busy && !root.cancelRequested
                text: root.cancelRequested ? "正在取消…" : "取消任务"
                icon.name: "process-stop"
                onClicked: root.cancelOperation()
            }
        }
        QQC2.Label {
            objectName: "packExportOtherTaskHint"
            Layout.fillWidth: true
            visible: root.busy && root.ownTask.length === 0
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            text: "另一个整合包任务正在进行（不属于本窗口）：本窗口不显示它的进度，也不会取消它。完成后再继续。"
        }

        // ---- 作者可编辑的包信息 ----
        Rectangle {
            objectName: "packExportFormCard"
            Layout.fillWidth: true
            radius: Kirigami.Units.cornerRadius
            color: Kirigami.Theme.alternateBackgroundColor
            implicitHeight: formLayout.implicitHeight + Kirigami.Units.smallSpacing * 2
            ColumnLayout {
                id: formLayout
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: Kirigami.Units.smallSpacing
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing / 2
                        QQC2.Label { text: "整合包名称"; color: Kirigami.Theme.neutralTextColor }
                        QQC2.TextField {
                            id: nameField
                            objectName: "packExportNameField"
                            Layout.fillWidth: true
                            placeholderText: "整合包名称"
                            text: String(root.exportInfoData.name || "")
                            enabled: root.infoReady && !root.busy
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 14
                        spacing: Kirigami.Units.smallSpacing / 2
                        QQC2.Label { text: "版本"; color: Kirigami.Theme.neutralTextColor }
                        QQC2.TextField {
                            id: versionField
                            objectName: "packExportVersionField"
                            Layout.fillWidth: true
                            placeholderText: "例如 1.0.0"
                            text: String(root.exportInfoData.version || "")
                            enabled: root.infoReady && !root.busy
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing / 2
                        QQC2.Label { text: "图标"; color: Kirigami.Theme.neutralTextColor }
                        QQC2.TextField {
                            id: iconField
                            objectName: "packExportIconField"
                            Layout.fillWidth: true
                            placeholderText: "图标名称或图片地址（可留空）"
                            text: String(root.exportInfoData.icon || "")
                            enabled: root.infoReady && !root.busy
                        }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: "图标显示在实例列表；可填写图标名称或图片地址。"
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing / 2
                    QQC2.Label { text: "描述"; color: Kirigami.Theme.neutralTextColor }
                    QQC2.TextArea {
                        id: descriptionArea
                        objectName: "packExportDescription"
                        Layout.fillWidth: true
                        Layout.preferredHeight: Kirigami.Units.gridUnit * 3.2
                        wrapMode: TextEdit.Wrap
                        placeholderText: "整合包描述（可留空）；导入预览会显示这段文字。"
                        text: String(root.exportInfoData.description || "")
                        enabled: root.infoReady && !root.busy
                        selectByMouse: true
                    }
                }
            }
        }

        // ---- 导出内容列表 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.textColor
                font.bold: true
                text: "导出内容（共 " + root.itemList.length + " 项，已选 " + root.selectedCount + " 项）"
            }
            QQC2.Button {
                objectName: "packIdentifyButton"
                text: root.busy && root.ownTask === "identify" ? "正在识别…" : "识别模组"
                icon.name: "search"
                QQC2.ToolTip.visible: hovered
                QQC2.ToolTip.text: "按文件指纹自动填写模组的平台、项目与版本 ID（只处理未放入 data 且 ID 不完整的模组）"
                enabled: root.hasController && root.infoReady && !root.busy && root.modCount > 0
                onClicked: root.startIdentify()
            }
            QQC2.Button {
                objectName: "packExportSelectAllButton"
                text: "全选"
                flat: true
                enabled: root.hasController && root.infoReady && !root.busy && root.itemList.length > 0
                onClicked: root.setAllExportSelected(true)
            }
            QQC2.Button {
                objectName: "packExportSelectNoneButton"
                text: "全不选"
                flat: true
                enabled: root.hasController && root.infoReady && !root.busy && root.itemList.length > 0
                onClicked: root.setAllExportSelected(false)
            }
        }
        QQC2.Label {
            objectName: "packExportStaticHint"
            Layout.fillWidth: true
            visible: root.infoReady && root.itemList.length > 0
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            text: "勾选 = 随包放入 data（导入时无需联网；目录按顶层一次勾选）。模组不勾选且来源 ID 完整时只写入 mods.txt，由导入端按 ID 下载；未勾选且 ID 不完整会导致无法导出。"
        }
        QQC2.Label {
            objectName: "packExportHint"
            Layout.fillWidth: true
            visible: root.infoReady && text.length > 0
            wrapMode: Text.WordWrap
            color: root.selectionHintColor()
            text: root.selectionHint()
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: Kirigami.Units.gridUnit * 7

            QQC2.Label {
                objectName: "packExportEmptyHint"
                anchors.centerIn: parent
                width: Math.min(parent.width, Kirigami.Units.gridUnit * 30)
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                visible: !root.infoReady || root.itemList.length === 0
                color: Kirigami.Theme.neutralTextColor
                text: {
                    if (!root.infoReady) {
                        if (root.busy && root.ownTask.length > 0)
                            return "正在读取实例文件…"
                        if (root.busy)
                            return "另一个整合包任务正在进行，完成后再继续。"
                        if (root.localError.length > 0)
                            return "暂时无法读取导出内容；请根据上方提示处理后点「重新读取」。"
                        if (root.prepared)
                            return "导出内容已被其他窗口切换或已失效；请点「重新读取」重新载入这个实例。"
                        return "正在准备导出内容；若长时间没有反应，请点「重新读取」。"
                    }
                    return "这个实例没有可导出的内容；仍可导出一个只含游戏版本与加载器信息的整合包。"
                }
            }

            ListView {
                id: exportList
                objectName: "packExportList"
                anchors.fill: parent
                visible: root.infoReady && root.itemList.length > 0
                clip: true
                spacing: Kirigami.Units.smallSpacing
                boundsBehavior: Flickable.StopAtBounds
                // 稳定模型：控制器刷新条目时原地更新行，不重建委托，避免手填 ID 时丢焦点/丢值。
                model: exportModel
                QQC2.ScrollBar.vertical: QQC2.ScrollBar { policy: QQC2.ScrollBar.AsNeeded }
                delegate: Rectangle {
                    id: exportRow
                    readonly property var entry: model.rowEntry
                    readonly property int rowIndex: entry ? Number(entry.index) : -1
                    readonly property bool isMod: !!entry && entry.isMod === true
                    readonly property string title: root.itemTitle(entry)
                    readonly property string path: String(entry && entry.path || "").trim()
                    readonly property string itemError: root.itemErrorText(entry)
                    width: exportList.width
                    implicitHeight: exportBody.implicitHeight + Kirigami.Units.smallSpacing * 2
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.alternateBackgroundColor

                    // 委托内输入框用 modProjectField / modVersionField，避免与窗口顶部的整合包版本框 id 重复。
                    function commitIds() {
                        if (!root.hasController || root.busy || !exportRow.isMod)
                            return
                        var picked = String(platformBox.currentText || "").trim().toLowerCase()
                        if (picked === "（选择平台）")
                            picked = ""
                        root.applyModIds(exportRow.rowIndex, picked, String(modProjectField.text || "").trim(), String(modVersionField.text || "").trim())
                    }

                    RowLayout {
                        id: exportBody
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: Kirigami.Units.smallSpacing
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.CheckBox {
                            objectName: "packExportCheck-" + exportRow.rowIndex
                            Layout.alignment: Qt.AlignTop
                            text: exportRow.isMod ? "放入 data" : (exportRow.path.indexOf("mods/") === 0 ? "放入 data" : "整个目录")
                            checked: !!exportRow.entry && exportRow.entry.selected === true
                            enabled: root.hasController && !root.busy
                            onToggled: {
                                if (root.hasController)
                                    root.controller.selectExport(exportRow.rowIndex, checked)
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing / 2
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                Kirigami.Icon {
                                    source: exportRow.isMod ? "package-x-generic"
                                            : (exportRow.path.indexOf("mods/") === 0 ? "application-x-archive" : "folder")
                                    implicitWidth: Kirigami.Units.iconSizes.small
                                    implicitHeight: Kirigami.Units.iconSizes.small
                                }
                                QQC2.Label {
                                    objectName: "packExportTitle-" + exportRow.rowIndex
                                    Layout.fillWidth: true
                                    text: exportRow.title
                                    color: Kirigami.Theme.textColor
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                QQC2.Label {
                                    text: root.itemKindLabel(exportRow.entry)
                                    color: Kirigami.Theme.neutralTextColor
                                }
                                QQC2.Label {
                                    objectName: "packExportState-" + exportRow.rowIndex
                                    text: root.itemStateLabel(exportRow.entry)
                                    color: root.itemStateColor(exportRow.entry)
                                    font.bold: true
                                }
                            }
                            QQC2.Label {
                                Layout.fillWidth: true
                                visible: exportRow.path.length > 0 && exportRow.path !== exportRow.title
                                text: exportRow.path
                                color: Kirigami.Theme.neutralTextColor
                                elide: Text.ElideMiddle
                            }
                            QQC2.Label {
                                objectName: "packExportItemError-" + exportRow.rowIndex
                                Layout.fillWidth: true
                                visible: exportRow.itemError.length > 0
                                wrapMode: Text.WordWrap
                                color: Kirigami.Theme.negativeTextColor
                                text: exportRow.itemError
                            }
                            // 只为模组显示来源 ID 编辑；目录 / mods 内非 .jar 文件不写入 mods.txt。
                            Flow {
                                Layout.fillWidth: true
                                visible: exportRow.isMod
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.ComboBox {
                                    id: platformBox
                                    objectName: "packExportPlatform-" + exportRow.rowIndex
                                    width: Kirigami.Units.gridUnit * 10
                                    model: root.platformChoices(exportRow.entry)
                                    currentIndex: root.platformIndex(exportRow.entry)
                                    enabled: root.hasController && !root.busy
                                    onActivated: exportRow.commitIds()
                                }
                                QQC2.TextField {
                                    id: modProjectField
                                    objectName: "packExportProject-" + exportRow.rowIndex
                                    width: Kirigami.Units.gridUnit * 11
                                    placeholderText: "项目 ID"
                                    text: root.idValue(exportRow.entry, "projectId")
                                    enabled: root.hasController && !root.busy
                                    onTextEdited: root.setIdDraft(exportRow.rowIndex, "projectId", text, exportRow.entry)
                                    onEditingFinished: exportRow.commitIds()
                                }
                                QQC2.TextField {
                                    id: modVersionField
                                    objectName: "packExportVersion-" + exportRow.rowIndex
                                    width: Kirigami.Units.gridUnit * 11
                                    placeholderText: "版本 ID"
                                    text: root.idValue(exportRow.entry, "versionId")
                                    enabled: root.hasController && !root.busy
                                    onTextEdited: root.setIdDraft(exportRow.rowIndex, "versionId", text, exportRow.entry)
                                    onEditingFinished: exportRow.commitIds()
                                }
                            }
                            QQC2.Label {
                                objectName: "packExportItemHint-" + exportRow.rowIndex
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: (exportRow.isMod && !root.idsComplete(exportRow.entry) && exportRow.entry.selected !== true)
                                       ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                                text: root.itemHint(exportRow.entry)
                            }
                        }
                    }
                }
            }
        }

        // ---- 底部操作 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Button {
                objectName: "packExportCloseButton"
                text: "关闭"
                icon.name: "window-close"
                onClicked: root.close()
            }
            QQC2.Button {
                objectName: "packExportReloadButton"
                text: "重新读取"
                icon.name: "view-refresh"
                enabled: root.hasController && !root.busy
                onClicked: root.reload()
            }
            Item { Layout.fillWidth: true }
            QQC2.Label {
                Layout.maximumWidth: Kirigami.Units.gridUnit * 20
                elide: Text.ElideRight
                visible: !root.busy && root.exportedPath.length > 0
                text: "上次导出：" + root.exportedPath
                color: Kirigami.Theme.neutralTextColor
            }
            QQC2.Button {
                objectName: "packExportStartButton"
                text: root.busy && root.ownTask === "export" ? "正在导出…" : "开始导出…"
                icon.name: "document-export"
                highlighted: true
                enabled: root.hasController && root.infoReady && !root.busy && root.invalidUnselectedCount === 0
                onClicked: saveDialog.open()
            }
        }
    }

    // .7z 保存对话框：确认后传 file:// URL 给导出；后缀由对话框与控制器共同保证为 .7z。
    FileDialog {
        id: saveDialog
        objectName: "packExportSaveDialog"
        title: "保存整合包（.7z）"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "7z"
        nameFilters: ["LQJ 整合包 (*.7z)", "所有文件 (*)"]
        onAccepted: root.exportTo(String(selectedFile))
    }
}
