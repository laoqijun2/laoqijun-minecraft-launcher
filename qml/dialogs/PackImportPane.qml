// 整合包导入面板：读取来源（本地 .mrpack / .7z / .zip、文件夹或 HTTPS 直链）→ 预览并逐项勾选 → 远程缺件手选本地文件补齐 → 导入为新实例。
// 面板由「新建实例」窗口承载，本身不是窗口。实例名 / 分组 / 图标由父窗口通过 instanceName / groupName / iconName
// 绑定传入；解析出包信息后通过 suggested(name, icon) 回填父窗口；导入成功后发出 completed() 通知父窗口收尾。
// 上下文属性 packs（PackController）。共享任务：同一时间只进行一个整合包任务；控制器忙时不抢占、不取消
// 其他窗口的任务，等空闲后再清理旧预览。用 typeof 守卫与注入控制器，便于独立测试。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

Item {
    id: root
    objectName: "packImportPane"

    // 由父窗口绑定传入；解析后回填。
    property string instanceName: ""
    property string groupName: ""
    property string iconName: ""
    // 解析出整合包名称与图标后通知父窗口回填；未解析或字段为空时不发。
    signal suggested(string name, string icon)
    // 导入成功：新实例已创建并选中，父窗口据此关闭新建窗口并清理。
    signal completed()

    property var controller: (typeof packs !== "undefined" ? packs : null)
    readonly property bool hasController: root.controller !== null && root.controller !== undefined
    readonly property bool busy: root.hasController ? root.controller.busy === true : false
    readonly property var previewData: root.hasController ? (root.controller.preview || ({})) : ({})
    readonly property var entryList: root.hasController ? (root.controller.entries || []) : []
    readonly property bool previewReady: root.hasController
        && root.previewData !== null && root.previewData !== undefined
        && String(root.previewData.minecraft || "").trim().length > 0
    readonly property real progressValue: root.hasController ? Number(root.controller.progress) : -1
    readonly property int totalCount: root.entryList ? root.entryList.length : 0
    readonly property int selectedCount: {
        var list = root.entryList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].selected === true)
                ++count
        }
        return count
    }
    // 已勾选、尚待手动补齐的条目数：远程缺件 + 未随包的版本组件（核心补丁/核心替换/OptiFine）。
    // 只有这些能手动选择本地文件补齐（replaceFile 只处理无 source 的 remote/组件条目），
    // 未补齐前不允许开始导入。包内缺件（local=true）不能手选替换：请重新检查来源，或取消勾选跳过；
    // 非必需的远程缺件也可取消勾选跳过。
    function entryNeedsFile(entry) {
        if (!entry || entry.selected !== true || entry.local !== false)
            return false
        if (root.entryNeedsRepair(entry))
            return true
        return root.entryIsComponent(entry) && String(entry.replacement || "").trim().length === 0
    }
    readonly property int pendingRepairCount: {
        var list = root.entryList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (root.entryNeedsFile(list[i]))
                ++count
        }
        return count
    }
    // 已勾选、来自包内且缺件的条目数：仅用于提示重新检查来源，不由本窗口手选补齐。
    readonly property int localMissingCount: {
        var list = root.entryList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].selected === true && list[i].local === true && root.entryNeedsRepair(list[i]))
                ++count
        }
        return count
    }
    readonly property string effectiveName: {
        var typed = String(root.instanceName || "").trim()
        if (typed.length > 0)
            return typed
        return String(root.previewReady ? (root.previewData.name || "") : "").trim()
    }
    readonly property string effectiveGroup: String(root.groupName || "").trim()

    // 由本面板发起且仍在进行的任务："" / "inspect" / "import"。
    property string ownTask: ""
    // 本面板发起的导入已成功、等待 imported 收尾（busyChanged 会先于 imported 到达）。
    property bool ownImport: false
    // 面板创建时控制器正忙（可能是另一窗口的任务），等空闲后再清理旧状态。
    property bool pendingReset: false
    property bool cancelRequested: false
    // 当前界面语言：让读取控制器文案的绑定在热切换后重算（不依赖业务信号）。
    readonly property string i18nLanguage: (typeof i18n !== "undefined" && i18n !== null) ? String(i18n.language || "") : ""
    // 本面板的状态/错误保存“文案工厂 + 原始动态文本 + 所属操作的消息快照”，展示为只读绑定；
    // 切换界面语言后随重译自动刷新：稳定键消息按当前语言重渲染，原始外部文本原样直通。
    property var localErrorSpec: null
    property string localErrorRaw: ""
    property var localErrorSnapshot: null
    readonly property string localError: {
        var lang = root.i18nLanguage
        if (root.localErrorSnapshot) return root.renderMessageSnapshot(root.localErrorSnapshot)
        return root.localErrorRaw.length > 0 ? root.localErrorRaw : (root.localErrorSpec ? root.localErrorSpec() : "")
    }
    property var localMessageSpec: null
    property string localMessageRaw: ""
    property var localMessageSnapshot: null
    readonly property string localMessage: {
        var lang = root.i18nLanguage
        if (root.localMessageSnapshot) return root.renderMessageSnapshot(root.localMessageSnapshot)
        return root.localMessageRaw.length > 0 ? root.localMessageRaw : (root.localMessageSpec ? root.localMessageSpec() : "")
    }

    function setLocalError(spec, raw, snapshot) {
        root.localErrorSpec = spec || null
        root.localErrorRaw = raw || ""
        root.localErrorSnapshot = snapshot || null
    }
    function setLocalMessage(spec, raw, snapshot) {
        root.localMessageSpec = spec || null
        root.localMessageRaw = raw || ""
        root.localMessageSnapshot = snapshot || null
    }
    // 控制器状态快照：保留所属操作的稳定消息（token 或 稳定键+参数），读取时才按当前语言渲染。
    function renderMessageSnapshot(snapshot) {
        if (!snapshot || typeof snapshot !== "object") return ""
        if (snapshot.token !== undefined && snapshot.token !== null && root.hasController
                && typeof root.controller.messageText === "function") {
            var tokenText = root.controller.messageText(snapshot.token)
            if (tokenText !== undefined && tokenText !== null && String(tokenText).length > 0)
                return String(tokenText)
        }
        var key = snapshot.key !== undefined && snapshot.key !== null ? String(snapshot.key) : ""
        if (key.length > 0) {
            if (typeof i18n !== "undefined" && i18n !== null && typeof i18n.text === "function")
                return String(i18n.text(key, snapshot.args || []))
            return String(snapshot.text !== undefined && snapshot.text !== null ? snapshot.text : key)
        }
        if (snapshot.raw !== undefined && snapshot.raw !== null)
            return String(snapshot.raw)
        return String(snapshot.text !== undefined && snapshot.text !== null ? snapshot.text : "")
    }
    function controllerMessageSnapshot(kind) {
        if (!root.hasController) return null
        var value = kind === "error" ? root.controller.errorMessage : root.controller.statusMessage
        if (!value || typeof value !== "object") return null
        if (value.token !== undefined && value.token !== null) return value
        if (value.key !== undefined && value.key !== null && String(value.key).length > 0) return value
        if (value.raw !== undefined && value.raw !== null) return value
        return null
    }
    function snapshotControllerError() {
        var snap = root.controllerMessageSnapshot("error")
        if (snap) { root.setLocalError(null, "", snap); return true }
        var err = String(root.controller.error || "")
        if (err.length > 0) { root.setLocalError(null, err); return true }
        return false
    }
    function snapshotControllerMessage() {
        var snap = root.controllerMessageSnapshot("status")
        if (snap) { root.setLocalMessage(null, "", snap); return true }
        var status = String(root.controller.status || "")
        if (status.length > 0) { root.setLocalMessage(null, status); return true }
        return false
    }
    property bool localSuccess: false
    property bool suggestionSent: false
    property string lastSuggestedName: ""
    property string lastSuggestedIcon: ""
    // 最近一次成功导入的实例 ID，方便父窗口不接 completed() 时查询；正常流程请用 completed()。
    property string importedInstanceId: ""

    function loaderLabel(key) {
        var name = String(key || "").trim().toLowerCase()
        if (name === "" || name === "none") return qsTrId("pack.common.vanilla")
        if (name === "fabric") return "Fabric"
        if (name === "quilt") return "Quilt"
        if (name === "forge") return "Forge"
        if (name === "neoforge") return "NeoForge"
        if (name === "liteloader") return "LiteLoader"
        if (name === "legacyfabric") return "Legacy Fabric"
        return String(key)
    }

    function previewDisplayName() {
        var name = root.previewReady ? String(root.previewData.name || "") : ""
        return name.trim().length > 0 ? name : qsTrId("pack.import.preview.unnamed")
    }

    function previewMetaText() {
        if (!root.previewReady)
            return ""
        var p = root.previewData
        var parts = []
        parts.push(qsTrId("pack.common.gameVersion").arg(String(p.minecraft || "?")))
        var loader = String(p.loader || "none")
        if (loader === "none" || loader.length === 0) {
            parts.push(qsTrId("pack.common.loaderVanilla"))
        } else {
            var version = String(p.loaderVersion || "").trim()
            parts.push(qsTrId("pack.common.loader").arg(root.loaderLabel(loader) + (version.length > 0 ? " " + version : "")))
        }
        var format = String(p.format || "").trim()
        if (format.length > 0)
            parts.push(qsTrId("pack.import.meta.format").arg(format))
        parts.push(qsTrId("pack.import.meta.itemCount").arg(root.totalCount))
        return parts.join(" · ")
    }

    function previewWarningsText() {
        if (!root.previewReady)
            return ""
        var list = root.previewData.warnings || []
        if (!list || list.length === 0)
            return ""
        return qsTrId("pack.import.preview.warnings").arg(list.join(qsTrId("pack.common.listSeparator")))
    }

    // ---- 以旧接口（字段可能缺省）安全读取条目 ----
    function entryNeedsRepair(entry) {
        if (!entry)
            return false
        if (entry.missing === true)
            return true
        return String(entry.error || "").trim().length > 0
    }

    // 控制器只锁「必需且来自远程」的条目（source 为空，local=false）：必须选中，不能跳过。
    // 来自包内的条目（local=true，如存档、配置）均可取消选择，即使标记为必需。
    function entryLocked(entry) {
        return !!entry && entry.required === true && entry.local === false
    }

    // 只有无 source 的条目（远程条目与版本组件，local=false）能通过 replaceFile 手选本地文件补齐；
    // 版本组件即使尚未尝试导入也应直接提供「补齐文件…」；包内缺件不能手选替换，应重新检查来源或取消勾选跳过。
    function entryRepairable(entry) {
        return !!entry && entry.local === false
            && (root.entryNeedsRepair(entry) || root.entryIsComponent(entry))
    }

    // 版本组件（核心补丁 / 核心替换 / OptiFine 安装包）：未随包时由玩家手选匹配的本地
    // 文件补齐，不能取消勾选；随包补丁可取消勾选以禁用。普通远程与本文件规则不变。
    function entryComponentKind(entry) {
        return String(entry && entry.componentKind || "").trim().toLowerCase()
    }

    function entryIsComponent(entry) {
        var kind = root.entryComponentKind(entry)
        return kind === "patch" || kind === "replacement" || kind === "optifine"
    }

    function entryComponentLabel(entry) {
        var kind = root.entryComponentKind(entry)
        if (kind === "patch") return qsTrId("pack.import.component.patch")
        if (kind === "replacement") return qsTrId("pack.import.component.replacement")
        if (kind === "optifine") return qsTrId("pack.import.component.optifine")
        return qsTrId("pack.import.component.generic")
    }

    function entryTitle(entry) {
        if (!entry)
            return ""
        // 标题与路径是原始数据：只用 trim 判断是否为空，展示时保留原值（含首尾空格）。
        var title = String(entry.title || "")
        if (title.trim().length > 0)
            return title
        var path = String(entry.path || "")
        if (path.trim().length > 0)
            return path
        var platform = String(entry.platform || "")
        return platform.trim().length > 0 ? platform : qsTrId("pack.common.unnamedContent")
    }

    function entryStateLabel(entry) {
        if (root.entryNeedsRepair(entry))
            return qsTrId("pack.import.state.missing")
        if (String(entry && entry.replacement || "").trim().length > 0)
            return qsTrId("pack.import.state.repaired")
        var kind = root.entryComponentKind(entry)
        if (kind === "patch" && entry && entry.local === true)
            return qsTrId("pack.import.state.bundledPatch")
        if (root.entryIsComponent(entry))
            return qsTrId("pack.import.state.needsRepair")
        if (entry && entry.local === true)
            return qsTrId("pack.import.state.localFile")
        return qsTrId("pack.import.state.remote")
    }

    function entryStateColor(entry) {
        if (root.entryNeedsRepair(entry))
            return Kirigami.Theme.negativeTextColor
        if (String(entry && entry.replacement || "").trim().length > 0)
            return Kirigami.Theme.positiveTextColor
        return Kirigami.Theme.neutralTextColor
    }

    function entryDetail(entry) {
        if (!entry)
            return ""
        var replacementRaw = String(entry.replacement || "")
        var replacement = replacementRaw.trim()
        var kind = root.entryComponentKind(entry)
        if (root.entryNeedsRepair(entry)) {
            var message = String(entry.error || "").trim()
            if (entry.local === true) {
                // 包内原有内容缺失：不能手选替换，只能重新检查来源或跳过。
                if (message.length === 0)
                    message = qsTrId("pack.import.error.localMissing")
                return qsTrId("pack.import.error.localMissingAdvice").arg(message)
            }
            if (root.entryIsComponent(entry)) {
                // 版本组件缺件：必须手选匹配的本地文件补齐，不能跳过。
                if (message.length === 0)
                    message = qsTrId("pack.import.error.componentMissing").arg(root.entryComponentLabel(entry))
                if (replacement.length > 0)
                    return message + qsTrId("pack.import.error.replacementInvalid").arg(replacementRaw)
                return qsTrId("pack.import.error.componentRepair").arg(message)
            }
            // 远程条目缺件（含缺少 CurseForge API Key、作者禁止自动分发等）：可手选本地文件补齐。
            if (message.length === 0)
                message = qsTrId("pack.import.error.remoteUnavailable")
            if (replacement.length > 0)
                return message + qsTrId("pack.import.error.replacementInvalid").arg(replacementRaw)
            return qsTrId("pack.import.error.remoteRepair").arg(message)
        }
        if (entry.local === true) {
            if (replacement.length > 0)
                return qsTrId("pack.import.detail.localReplacement").arg(replacementRaw)
            if (kind === "patch")
                return qsTrId("pack.import.detail.bundledPatch")
            return qsTrId("pack.import.detail.bundled")
        }
        if (root.entryIsComponent(entry)) {
            if (replacement.length > 0)
                return qsTrId("pack.import.detail.localReplacement").arg(replacementRaw)
            if (kind === "patch")
                return qsTrId("pack.import.detail.missingPatch")
            if (kind === "replacement")
                return qsTrId("pack.import.detail.missingReplacement")
            if (kind === "optifine")
                return qsTrId("pack.import.detail.missingOptifine")
        }
        var platform = String(entry.platform || "").trim()
        var project = String(entry.projectId || "").trim()
        var version = String(entry.versionId || "").trim()
        var parts = []
        parts.push(platform.length > 0 ? qsTrId("pack.import.detail.platform").arg(platform) : qsTrId("pack.import.state.remote"))
        if (project.length > 0)
            parts.push(qsTrId("pack.import.detail.project").arg(project))
        if (version.length > 0)
            parts.push(qsTrId("pack.common.versionWithValue").arg(version))
        return qsTrId("pack.import.detail.remoteMeta").arg(parts.join(" · "))
    }

    function formatSize(bytes) {
        var value = Number(bytes)
        if (!isFinite(value) || value < 0)
            return ""
        if (value < 1024)
            return value + " B"
        if (value < 1024 * 1024)
            return (value / 1024).toFixed(value < 10240 ? 1 : 0) + " KB"
        if (value < 1024 * 1024 * 1024)
            return (value / 1048576).toFixed(1) + " MB"
        return (value / 1073741824).toFixed(2) + " GB"
    }

    function selectionHint() {
        if (!root.hasController)
            return qsTrId("pack.import.error.controllerUnavailable")
        if (!root.previewReady)
            return ""
        if (root.pendingRepairCount > 0)
            return qsTrId("pack.import.hint.pendingRepair").arg(root.pendingRepairCount)
        if (root.localMissingCount > 0)
            return qsTrId("pack.import.hint.localMissing").arg(root.localMissingCount)
        if (root.selectedCount === 0)
            return qsTrId("pack.import.hint.noneSelected")
        return qsTrId("pack.import.hint.default")
    }

    function selectionHintColor() {
        if (root.pendingRepairCount > 0 || !root.hasController)
            return Kirigami.Theme.negativeTextColor
        return Kirigami.Theme.neutralTextColor
    }

    // 只展示本面板自己的状态：控制器状态仅在本次任务进行中读取，结束后已快照到 localMessage / localError；
    // 其他窗口任务的状态与错误不会出现在这里。
    function statusLine() {
        var lang = root.i18nLanguage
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

    function localPath(url) {
        var text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function maybeSuggest() {
        if (!root.hasController)
            return
        var p = root.controller.preview || ({})
        var name = String(p.name || "").trim()
        var icon = String(p.icon || "").trim()
        if (name.length === 0 && icon.length === 0) {
            // 预览被清空（重新检查 / reset）：允许下次解析重新回填。
            root.suggestionSent = false
            root.lastSuggestedName = ""
            root.lastSuggestedIcon = ""
            return
        }
        if (root.suggestionSent && name === root.lastSuggestedName && icon === root.lastSuggestedIcon)
            return
        root.suggestionSent = true
        root.lastSuggestedName = name
        root.lastSuggestedIcon = icon
        root.suggested(name, icon)
    }

    function clearFeedback() {
        root.setLocalError(null)
        root.setLocalMessage(null)
        root.localSuccess = false
        root.cancelRequested = false
        root.ownImport = false
    }

    function startInspect() {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        root.importedInstanceId = ""
        var source = String(sourceField.text || "").trim()
        if (source.length === 0) {
            root.setLocalError(function() { return qsTrId("pack.import.error.sourceEmpty") })
            return
        }
        root.ownTask = "inspect"
        var accepted = root.controller.inspectSource(source)
        if (!root.busy) {
            root.ownTask = ""
            root.ownImport = false
            if (!root.snapshotControllerError() && !accepted)
                root.setLocalError(function() { return qsTrId("pack.import.error.inspectStart") })
        }
    }

    function startImport() {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        if (!root.previewReady) {
            root.setLocalError(function() { return qsTrId("pack.import.error.previewRequired") })
            return
        }
        if (root.pendingRepairCount > 0) {
            root.setLocalError(function() { return qsTrId("pack.import.error.pendingRepair").arg(root.pendingRepairCount) })
            return
        }
        if (root.effectiveName.length === 0) {
            root.setLocalError(function() { return qsTrId("pack.import.error.instanceNameRequired") })
            return
        }
        root.importedInstanceId = ""
        var p = root.controller.preview || ({})
        var name = root.effectiveName
        var group = root.effectiveGroup
        var icon = String(root.iconName || "").trim() || String(p.icon || "").trim()
        root.ownTask = "import"
        root.ownImport = true
        var accepted = root.controller.importPack(name, group, icon)
        if (!root.busy) {
            root.ownTask = ""
            root.ownImport = false
            if (!root.snapshotControllerError() && !accepted)
                root.setLocalError(function() { return qsTrId("pack.import.error.importStart") })
        }
    }

    function cancelOperation() {
        if (!root.hasController || !root.busy || root.ownTask.length === 0)
            return
        root.setLocalError(null)
        root.localSuccess = false
        root.cancelRequested = true
        root.setLocalMessage(function() { return qsTrId("pack.common.cancelRequested") })
        root.controller.cancel()
    }

    // 远程缺件手选本地文件（控制器 replaceFile 只处理 remote 条目）：按条目结果判断成败，
    // 不依赖控制器残留的旧 error；失败时保持按钮可用以便再次更换。
    function applyReplacement(index, fileUrl) {
        if (!root.hasController || root.busy)
            return
        var url = String(fileUrl || "").trim()
        if (url.length === 0)
            return
        root.clearFeedback()
        root.controller.replaceFile(Number(index), url)
        var list = root.controller.entries || []
        var row = null
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && Number(list[i].index) === Number(index)) {
                row = list[i]
                break
            }
        }
        if (row && root.entryNeedsRepair(row)) {
            if (!root.snapshotControllerError())
                root.setLocalError(function() { return qsTrId("pack.import.error.replacementRejected") })
        } else if (row && row.local === false) {
            var chosen = String(row.replacement || "").trim()
            if (chosen.length > 0)
                root.setLocalMessage(function() { return qsTrId("pack.import.message.replacementChosen").arg(chosen) })
        }
    }

    function setAllSelected(enabled) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        var list = root.controller.entries || []
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (!entry || entry.selected === enabled)
                continue
            // 只跳过「必需且来自远程」的锁定项；包内项（即使必需）与非必需远程项都可取消勾选。
            if (!enabled && entry.required === true && entry.local === false)
                continue
            root.controller.setSelected(entry.index, enabled)
        }
    }

    function handleBusyChanged() {
        if (!root.hasController || root.busy)
            return
        if (root.ownTask.length > 0) {
            var err = String(root.controller.error || "")
            if (root.cancelRequested) {
                if (err.length > 0)
                    root.snapshotControllerError()
                else
                    root.setLocalMessage(function() { return qsTrId("pack.common.cancelled") })
                root.localSuccess = false
                root.cancelRequested = false
                root.ownImport = false
            } else if (err.length > 0) {
                root.snapshotControllerError()
                root.localSuccess = false
                root.ownImport = false
            } else {
                // 导入成功时 imported 紧跟在 busyChanged 之后；保留 ownImport 直到收尾。
                root.snapshotControllerMessage()
                if (root.ownTask !== "import")
                    root.ownImport = false
            }
            root.ownTask = ""
        }
        if (root.pendingReset) {
            root.pendingReset = false
            root.controller.reset()
        }
    }

    function handleImported(id) {
        // 只收尾本面板发起的导入：其他窗口的 imported 不关闭本面板、不改变本面板状态。
        if (!root.ownImport)
            return
        root.ownImport = false
        root.ownTask = ""
        root.cancelRequested = false
        root.setLocalError(null)
        root.localSuccess = true
        root.setLocalMessage(function() { return qsTrId("pack.import.message.done") })
        root.importedInstanceId = String(id || "")
        root.completed()
    }

    function openFolderPicker() {
        if (root.busy)
            return
        if (folderPickerLoader.item && folderPickerLoader.item.opened)
            return
        folderPickerLoader.active = true
    }

    Component.onCompleted: {
        if (root.hasController) {
            if (root.controller.busy)
                root.pendingReset = true
            else
                root.controller.reset()
        }
        root.maybeSuggest()
    }

    Component.onDestruction: {
        // 本面板发起且仍在进行的任务在面板销毁时取消，避免留下无人接收的任务。
        if (root.hasController && root.ownTask.length > 0 && root.controller.busy)
            root.controller.cancel()
    }

    Connections {
        target: root.controller
        function onPreviewChanged() { root.maybeSuggest() }
        function onBusyChanged() { root.handleBusyChanged() }
        function onImported(id) { root.handleImported(id) }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: Kirigami.Units.smallSpacing
        anchors.rightMargin: Kirigami.Units.smallSpacing
        anchors.topMargin: Kirigami.Units.smallSpacing
        anchors.bottomMargin: Kirigami.Units.smallSpacing
        spacing: Kirigami.Units.smallSpacing

        // ---- 来源（本地归档 / 文件夹 / HTTPS 直链自动识别）与检查：小窗下保持单行 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.TextField {
                id: sourceField
                objectName: "packSourceField"
                Layout.fillWidth: true
                Layout.minimumWidth: Kirigami.Units.gridUnit * 6
                placeholderText: qsTrId("pack.import.source.placeholder")
                enabled: !root.busy
                onAccepted: root.startInspect()
            }
            QQC2.Button {
                objectName: "packBrowseFileButton"
                text: qsTrId("pack.import.source.browseFile")
                icon.name: "document-open"
                enabled: !root.busy
                HoverHandler { id: fileHover }
                QQC2.ToolTip.visible: fileHover.hovered
                QQC2.ToolTip.text: qsTrId("pack.import.source.browseFileTooltip")
                onClicked: archiveDialog.open()
            }
            QQC2.Button {
                objectName: "packBrowseFolderButton"
                text: qsTrId("pack.import.source.browseFolder")
                icon.name: "folder-open"
                enabled: !root.busy
                HoverHandler { id: folderHover }
                QQC2.ToolTip.visible: folderHover.hovered
                QQC2.ToolTip.text: qsTrId("pack.import.source.browseFolderTooltip")
                onClicked: root.openFolderPicker()
            }
            QQC2.Button {
                objectName: "packInspectButton"
                text: root.busy && root.ownTask === "inspect" ? qsTrId("pack.import.inspect.running")
                      : (root.previewReady ? qsTrId("pack.import.inspect.recheck") : qsTrId("pack.import.inspect.start"))
                icon.name: "view-refresh"
                highlighted: !root.previewReady
                enabled: root.hasController && !root.busy
                onClicked: root.startInspect()
            }
        }

        // ---- 进度 / 状态 / 取消（共享任务：忙时不抢占其他窗口的任务） ----
        QQC2.ProgressBar {
            objectName: "packProgressBar"
            Layout.fillWidth: true
            visible: root.busy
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
                objectName: "packStatusText"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                color: root.statusColor()
                text: root.statusLine()
            }
            QQC2.Button {
                objectName: "packCancelButton"
                visible: root.busy && root.ownTask.length > 0
                enabled: root.busy && !root.cancelRequested
                text: root.cancelRequested ? qsTrId("pack.common.cancelRequested") : qsTrId("pack.common.cancelTask")
                icon.name: "process-stop"
                onClicked: root.cancelOperation()
            }
        }
        QQC2.Label {
            objectName: "packOtherTaskHint"
            Layout.fillWidth: true
            visible: root.busy && root.ownTask.length === 0
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            text: qsTrId("pack.import.otherTaskHint")
        }

        // ---- 预览摘要（导入进行中收起，把高度留给进度与列表；描述 / 警告最多两行只是视觉裁切，悬停看原文） ----
        Rectangle {
            objectName: "packPreviewCard"
            Layout.fillWidth: true
            visible: root.previewReady && !(root.busy && root.ownTask === "import")
            radius: Kirigami.Units.cornerRadius
            color: Kirigami.Theme.alternateBackgroundColor
            implicitHeight: previewLayout.implicitHeight + Kirigami.Units.smallSpacing * 2
            ColumnLayout {
                id: previewLayout
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: Kirigami.Units.smallSpacing
                spacing: Kirigami.Units.smallSpacing / 2
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: String(root.previewData.icon || "").trim() || "package-x-generic"
                        implicitWidth: Kirigami.Units.gridUnit * 2
                        implicitHeight: Kirigami.Units.gridUnit * 2
                        Layout.alignment: Qt.AlignTop
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            QQC2.Label {
                                objectName: "packPreviewName"
                                Layout.fillWidth: true
                                text: root.previewDisplayName()
                                textFormat: Text.PlainText
                                color: Kirigami.Theme.textColor
                                font.bold: true
                                elide: Text.ElideRight
                            }
                            QQC2.Label {
                                objectName: "packPreviewVersion"
                                visible: text.length > 0
                                text: String(root.previewData.version || "").trim().length > 0
                                      ? qsTrId("pack.common.versionWithValue").arg(String(root.previewData.version || "")) : ""
                                textFormat: Text.PlainText
                                color: Kirigami.Theme.neutralTextColor
                            }
                        }
                        QQC2.Label {
                            objectName: "packPreviewMeta"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.neutralTextColor
                            text: root.previewMetaText()
                        }
                    }
                }
                QQC2.Label {
                    id: descriptionLabel
                    objectName: "packPreviewDescription"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    color: Kirigami.Theme.textColor
                    textFormat: Text.PlainText
                    text: String(root.previewData.description || "")
                    HoverHandler { id: descriptionHover }
                    QQC2.ToolTip {
                        objectName: "packPreviewDescriptionTooltip"
                        visible: descriptionHover.hovered && descriptionLabel.text.length > 0
                        text: descriptionLabel.text
                        contentItem: QQC2.Label {
                            text: descriptionLabel.text
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Kirigami.Theme.textColor
                        }
                    }
                }
                QQC2.Label {
                    id: warningsLabel
                    objectName: "packPreviewWarnings"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    color: Kirigami.Theme.negativeTextColor
                    textFormat: Text.PlainText
                    text: root.previewWarningsText()
                    HoverHandler { id: warningsHover }
                    QQC2.ToolTip {
                        objectName: "packPreviewWarningsTooltip"
                        visible: warningsHover.hovered && warningsLabel.text.length > 0
                        text: warningsLabel.text
                        contentItem: QQC2.Label {
                            text: warningsLabel.text
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Kirigami.Theme.textColor
                        }
                    }
                }
            }
        }

        // ---- 列表头 + 主要操作：已选计数、全选 / 全不选、开始导入（小窗下不占额外底栏） ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.previewReady
            QQC2.Label {
                objectName: "packEntriesHeader"
                Layout.fillWidth: true
                elide: Text.ElideRight
                color: Kirigami.Theme.textColor
                font.bold: true
                text: Format.formatArgs(qsTrId("pack.import.entries.selectedCount"), [root.selectedCount, root.totalCount])
            }
            QQC2.Button {
                objectName: "packSelectAllButton"
                text: qsTrId("pack.common.selectAll")
                flat: true
                enabled: root.hasController && !root.busy && root.previewReady && root.totalCount > 0
                onClicked: root.setAllSelected(true)
            }
            QQC2.Button {
                objectName: "packSelectNoneButton"
                text: qsTrId("pack.common.selectNone")
                flat: true
                enabled: root.hasController && !root.busy && root.previewReady && root.totalCount > 0
                onClicked: root.setAllSelected(false)
            }
            QQC2.Button {
                objectName: "packImportButton"
                text: root.busy && root.ownTask === "import" ? qsTrId("pack.import.import.running") : qsTrId("pack.import.import.start")
                icon.name: "document-import"
                highlighted: true
                enabled: root.hasController && !root.busy && root.previewReady && root.pendingRepairCount === 0
                HoverHandler { id: importHover }
                QQC2.ToolTip.visible: importHover.hovered
                QQC2.ToolTip.text: qsTrId("pack.import.import.tooltipName").arg(root.effectiveName.length > 0 ? root.effectiveName : qsTrId("pack.import.import.usePackName"))
                                     + (root.effectiveGroup.length > 0 ? qsTrId("pack.import.import.tooltipGroup").arg(root.effectiveGroup) : "")
                onClicked: root.startImport()
            }
        }
        QQC2.Label {
            objectName: "packSelectionHint"
            Layout.fillWidth: true
            visible: root.previewReady && !root.busy && text.length > 0
            wrapMode: Text.WordWrap
            color: root.selectionHintColor()
            text: root.selectionHint()
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: Kirigami.Units.gridUnit * 3

            // 空态：尚未读取整合包。
            ColumnLayout {
                anchors.centerIn: parent
                width: Math.min(parent.width, Kirigami.Units.gridUnit * 28)
                spacing: Kirigami.Units.smallSpacing
                visible: !root.previewReady
                Kirigami.Icon {
                    Layout.alignment: Qt.AlignHCenter
                    source: "package-x-generic"
                    implicitWidth: Kirigami.Units.gridUnit * 3
                    implicitHeight: Kirigami.Units.gridUnit * 3
                    opacity: 0.7
                }
                QQC2.Label {
                    objectName: "packEmptyHint"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: root.busy && root.ownTask === "inspect"
                          ? qsTrId("pack.import.empty.loading")
                          : qsTrId("pack.import.empty.hint")
                }
            }

            // 已读取但没有额外文件：只安装声明的游戏版本与加载器。
            QQC2.Label {
                anchors.centerIn: parent
                width: Math.min(parent.width, Kirigami.Units.gridUnit * 28)
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                visible: root.previewReady && root.totalCount === 0
                color: Kirigami.Theme.neutralTextColor
                text: qsTrId("pack.import.empty.noFiles")
            }

            ListView {
                id: entryList
                objectName: "packEntryList"
                anchors.fill: parent
                visible: root.previewReady && root.totalCount > 0
                clip: true
                spacing: Kirigami.Units.smallSpacing
                boundsBehavior: Flickable.StopAtBounds
                model: root.entryList
                QQC2.ScrollBar.vertical: QQC2.ScrollBar { policy: QQC2.ScrollBar.AsNeeded }
                delegate: Rectangle {
                    id: entryCard
                    readonly property var entry: modelData
                    readonly property bool needsRepair: root.entryNeedsRepair(entry)
                    readonly property bool locked: root.entryLocked(entry)
                    readonly property string title: root.entryTitle(entry)
                    readonly property string path: String(entry && entry.path || "")
                    width: ListView.view ? ListView.view.width : 0
                    implicitHeight: entryBody.implicitHeight + Kirigami.Units.smallSpacing * 2
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.alternateBackgroundColor

                    RowLayout {
                        id: entryBody
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: Kirigami.Units.smallSpacing
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.CheckBox {
                            objectName: "packEntryCheck-" + (entry ? entry.index : -1)
                            Layout.alignment: Qt.AlignTop
                            checked: !!entry && entry.selected === true
                            enabled: root.hasController && !root.busy && !entryCard.locked
                            onToggled: {
                                if (root.hasController)
                                    root.controller.setSelected(entry ? entry.index : -1, checked)
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing / 2
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    objectName: "packEntryTitle-" + (entry ? entry.index : -1)
                                    Layout.fillWidth: true
                                    text: entryCard.title
                                    textFormat: Text.PlainText
                                    color: Kirigami.Theme.textColor
                                    font.bold: true
                                    wrapMode: Text.WordWrap
                                }
                                QQC2.Label {
                                    visible: entryCard.path.length > 0 && entryCard.path !== entryCard.title
                                    text: entryCard.path
                                    textFormat: Text.PlainText
                                    color: Kirigami.Theme.neutralTextColor
                                    elide: Text.ElideMiddle
                                    Layout.maximumWidth: Kirigami.Units.gridUnit * 18
                                }
                                QQC2.Label {
                                    text: entry && entry.required === true ? qsTrId("pack.import.entry.required") : qsTrId("pack.import.entry.optional")
                                    color: Kirigami.Theme.neutralTextColor
                                }
                                QQC2.Label {
                                    objectName: "packEntryState-" + (entry ? entry.index : -1)
                                    text: root.entryStateLabel(entry)
                                    color: root.entryStateColor(entry)
                                    font.bold: true
                                }
                                QQC2.Label {
                                    text: root.formatSize(entry ? entry.size : -1)
                                    color: Kirigami.Theme.neutralTextColor
                                    visible: text.length > 0
                                }
                            }
                            QQC2.Label {
                                objectName: "packEntryDetail-" + (entry ? entry.index : -1)
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: entryCard.needsRepair ? Kirigami.Theme.negativeTextColor
                                                             : Kirigami.Theme.neutralTextColor
                                text: root.entryDetail(entry)
                                visible: text.length > 0
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                visible: root.entryRepairable(entryCard.entry)
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    color: Kirigami.Theme.neutralTextColor
                                    text: String(entry && entry.replacement || "").trim().length > 0
                                          ? qsTrId("pack.import.entry.repair.selectedInvalid")
                                          : qsTrId("pack.import.entry.repair.remoteMissing")
                                }
                                QQC2.Button {
                                    objectName: "packEntryRepair-" + (entry ? entry.index : -1)
                                    text: String(entry && entry.replacement || "").trim().length > 0 ? qsTrId("pack.import.entry.repair.changeFile") : qsTrId("pack.import.entry.repair.pickFile")
                                    icon.name: "document-open"
                                    enabled: root.hasController && !root.busy
                                    onClicked: {
                                        replaceDialog.replaceIndex = entry ? Number(entry.index) : -1
                                        replaceDialog.open()
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 归档文件选择：系统文件对话框（选择后回填来源并立即检查）。
    FileDialog {
        id: archiveDialog
        objectName: "packArchiveDialog"
        title: qsTrId("pack.import.archiveDialog.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("pack.import.archiveDialog.filter"), qsTrId("pack.common.fileFilter.all")]
        onAccepted: {
            sourceField.text = root.localPath(selectedFile)
            root.startInspect()
        }
    }

    // 缺件补齐：逐个条目选择本地文件（控制器会校验并替换）。
    FileDialog {
        id: replaceDialog
        objectName: "packReplaceDialog"
        title: qsTrId("pack.import.replaceDialog.title")
        property int replaceIndex: -1
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("pack.common.fileFilter.all")]
        onAccepted: {
            var index = replaceDialog.replaceIndex
            replaceDialog.replaceIndex = -1
            root.applyReplacement(index, String(selectedFile))
        }
    }

    // 目录选择器按需加载：点「选择文件夹…」才创建，关闭即卸载（与导入本地游戏对话框一致）。
    Loader {
        id: folderPickerLoader
        objectName: "packFolderPickerLoader"
        active: false
        source: "../FolderPicker.qml"
        onLoaded: {
            var start = String(sourceField.text || "").trim()
            item.title = Qt.binding(function() { return qsTrId("pack.import.folderPicker.title") })
            item.initialPath = start
            item.directoryChosen.connect(function(path) {
                sourceField.text = path
                root.startInspect()
            })
            item.open()
        }
        Connections {
            target: folderPickerLoader.item
            enabled: folderPickerLoader.item !== null
            function onClosed() { folderPickerLoader.active = false }
        }
    }
}