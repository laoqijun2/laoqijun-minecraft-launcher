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
import "../Format.js" as Format

QQC2.ApplicationWindow {
    id: root
    objectName: "packExportWindow"
    // 由实例窗口在创建时传入（Qt.createComponent(...).createObject(null, { instanceId: ... })）。
    required property string instanceId

    title: qsTrId("pack.export.window.title")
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
    readonly property var itemList: {
        var lang = root.i18nLanguage
        return root.hasController ? (root.controller.exportItems || []) : []
    }
    readonly property real progressValue: root.hasController ? Number(root.controller.progress) : -1

    // ---- 树形导出列表：后端给出扁平先序条目；QML 只做层级缩进、展开/折叠、三态显示与筛选，
    // 不改变模型索引，因此手填 ID 草稿与多选/筛选互不影响。缺 depth/isDir 等新字段的旧数据按扁平列表兼容。 ----
    // 折叠状态以路径（无路径时退回行号）为键，控制器刷新条目后保持折叠。
    property var collapsedPaths: ({})
    property string filterText: ""
    // 小屏紧凑模式：隐藏描述输入与次要说明，保证列表和底部按钮留在窗内。
    readonly property bool compact: root.height < 640 || root.width < 640
    // 每行的层级/祖先/半选信息（下标与 itemList 一一对应）。
    readonly property var rowMeta: {
        var list = root.itemList || []
        var out = []
        var stack = []
        for (var i = 0; i < list.length; ++i) {
            var e = list[i] || {}
            var depth = root.depthOf(e)
            if (depth > stack.length)
                depth = stack.length
            while (stack.length > depth)
                stack.pop()
            var ancestors = stack.slice()
            out.push({ path: root.pathOf(e), depth: depth, isDir: root.isDirEntry(e), ancestors: ancestors, hasChildren: false, selectedDescendant: false, partial: false })
            stack.push(i)
        }
        for (var k = 0; k < out.length; ++k) {
            var has = false
            var sel = false
            for (var j = k + 1; j < out.length; ++j) {
                if ((out[j].ancestors || []).indexOf(k) < 0)
                    break
                has = true
                if (list[j] && list[j].selected === true)
                    sel = true
            }
            out[k].hasChildren = has
            out[k].selectedDescendant = sel
            out[k].partial = !!(list[k] && list[k].partial === true) || (!!list[k] && list[k].selected !== true && sel)
        }
        return out
    }

    // 已通过 prepareExport 取得实例信息（exportInfo 带 instanceId 且与当前窗口匹配）。
    readonly property bool infoReady: root.hasController
        && String(root.exportInfoData.instanceId || "") === String(root.instanceId || "")
        && String(root.exportInfoData.minecraft || "").trim().length > 0

    // 「放入 data：N 项」按叶子条目计数：目录只作容器，避免目录与其子项重复计数。
    readonly property int selectedCount: {
        var list = root.itemList || []
        var meta = root.rowMeta
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].selected === true && !(meta[i] && meta[i].isDir && meta[i].hasChildren))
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
    // 未随包（且未明确排除）且来源 ID 不完整的模组：不补全 ID、不改为随包也不明确排除时导出会失败。
    readonly property int invalidUnselectedCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (entry && entry.isMod === true && entry.selected !== true
                    && root.modeOf(entry) !== "exclude" && !root.idsComplete(entry))
                ++count
        }
        return count
    }
    // 不随包、未排除且 ID 完整 -> 只写入 mods.txt 的远程模组数。
    readonly property int remoteCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (entry && entry.isMod === true && entry.selected !== true
                    && root.modeOf(entry) !== "exclude" && root.idsComplete(entry))
                ++count
        }
        return count
    }
    // 未随包且不会导出的叶子条目（含明确排除的模组、未勾选的普通文件与空目录）；有子项的目录不重复计数。
    readonly property int skippedCount: {
        var list = root.itemList || []
        var meta = root.rowMeta
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (!entry || entry.selected === true)
                continue
            // 补丁有独立的分发说明与确认，不计入「不导出」的普通文件/目录摘要。
            if (entry.isPatch === true)
                continue
            if (entry.isMod === true && root.modeOf(entry) !== "exclude")
                continue
            if (meta[i] && meta[i].isDir && meta[i].hasChildren)
                continue
            ++count
        }
        return count
    }
    readonly property int patchCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].isPatch === true)
                ++count
        }
        return count
    }
    readonly property int patchSelectedCount: {
        var list = root.itemList || []
        var count = 0
        for (var i = 0; i < list.length; ++i) {
            if (list[i] && list[i].isPatch === true && list[i].selected === true)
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
    // 当前界面语言：让读取控制器文案的绑定在热切换后重算（不依赖业务信号）。
    readonly property string i18nLanguage: (typeof i18n !== "undefined" && i18n !== null) ? String(i18n.language || "") : ""
    // 本窗口的状态/错误保存“文案工厂 + 原始动态文本 + 所属操作的消息快照”，展示为只读绑定；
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
    property string exportedPath: ""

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
        var list = ["", "modrinth", "curseforge"]
        var current = String(entry && entry.platform || "").trim().toLowerCase()
        if (current.length > 0 && list.indexOf(current) < 0)
            list.push(current)
        return list
    }

    // 平台值到显示文案的映射：空值（未选择哨兵）显示本地化占位文案，其余平台 id 原样显示。
    function platformLabel(value) {
        return value === "" ? qsTrId("pack.export.platform.placeholder") : String(value)
    }

    function platformChoiceLabels(entry) {
        var choices = root.platformChoices(entry)
        var labels = []
        for (var i = 0; i < choices.length; ++i)
            labels.push(root.platformLabel(choices[i]))
        return labels
    }

    function platformIndex(entry) {
        var current = String(entry && entry.platform || "").trim().toLowerCase()
        if (current.length === 0)
            return 0
        return root.platformChoices(entry).indexOf(current)
    }

    // ---- 导出树字段兼容读取：真实控制器提供 path/depth/isDir/partial/mode/isPatch；
    // 缺少这些字段的旧数据按扁平列表与 selected 推导，不要求测试假控制器立即升级。 ----
    function pathOf(entry) {
        if (!entry)
            return ""
        // 路径/标题是原始数据：只用 trim 判断是否为空，展示时保留原值。
        var p = String(entry.path || "")
        if (p.trim().length > 0) return p
        var title = String(entry.title || "")
        return title.trim().length > 0 ? title : ""
    }

    function depthOf(entry) {
        if (!entry || entry.depth === undefined || entry.depth === null)
            return 0
        var d = Number(entry.depth)
        return isFinite(d) && d > 0 ? Math.floor(d) : 0
    }

    function isPatchEntry(entry) {
        return !!entry && entry.isPatch === true
    }

    function isDirEntry(entry) {
        if (!entry)
            return false
        if (typeof entry.isDir === "boolean")
            return entry.isDir
        if (entry.isMod === true || entry.isPatch === true)
            return false
        // 旧数据没有 isDir：无扩展名的条目按目录处理（config / logs / saves / mods）。
        var p = root.pathOf(entry)
        if (p.length === 0)
            return false
        var last = p.substring(p.lastIndexOf("/") + 1)
        return last.indexOf(".") < 0
    }

    // 模组显式状态：bundle=随包（不写清单）/ manifest=仅写清单（需来源 ID）/ exclude=排除（无需 ID）。
    function modeOf(entry) {
        if (!entry)
            return "exclude"
        var mode = String(entry.mode || "").trim().toLowerCase()
        if (mode === "bundle" || mode === "manifest" || mode === "exclude")
            return mode
        if (entry.selected === true)
            return "bundle"
        if (entry.isMod === true)
            return "manifest"
        return "exclude"
    }

    function modeIndex(entry) {
        var mode = root.modeOf(entry)
        if (mode === "bundle")
            return 0
        if (mode === "manifest")
            return 1
        return 2
    }

    function canSetExportMode() {
        return root.hasController && typeof root.controller.setExportMode === "function"
    }

    function rowMetaAt(pos) {
        var meta = root.rowMeta || []
        var n = Number(pos)
        return (isFinite(n) && n >= 0 && n < meta.length) ? meta[n] : null
    }

    function isRowPartial(pos, entry) {
        if (!entry)
            return false
        var meta = root.rowMetaAt(pos)
        return !!(meta ? meta.partial : entry.partial === true)
    }

    // 目录三态：Checked=全部随包；PartiallyChecked=部分选中（后端 partial 或子项有选中但目录未全选）；Unchecked=未选。
    function rowCheckState(pos, entry) {
        if (!entry)
            return Qt.Unchecked
        if (root.isRowPartial(pos, entry))
            return Qt.PartiallyChecked
        return entry.selected === true ? Qt.Checked : Qt.Unchecked
    }

    function rowHasChildren(pos) {
        var meta = root.rowMetaAt(pos)
        return !!(meta && meta.hasChildren)
    }

    function collapseKey(path, pos) {
        var p = String(path || "").trim()
        return p.length > 0 ? "p:" + p : "i:" + String(Number(pos))
    }

    function isCollapsed(path, pos) {
        return !!(root.collapsedPaths && root.collapsedPaths[root.collapseKey(path, pos)])
    }

    function rowExpanded(path, pos) {
        return !root.isCollapsed(path, pos)
    }

    function toggleCollapsed(path, pos) {
        var key = root.collapseKey(path, pos)
        var next = {}
        for (var k in root.collapsedPaths)
            next[k] = root.collapsedPaths[k]
        if (next[key])
            delete next[key]
        else
            next[key] = true
        root.collapsedPaths = next
    }

    function collapseAllRows() {
        var next = {}
        var meta = root.rowMeta || []
        for (var i = 0; i < meta.length; ++i) {
            if (meta[i].hasChildren)
                next[root.collapseKey(meta[i].path, i)] = true
        }
        root.collapsedPaths = next
    }

    function expandAllRows() {
        if (root.collapsedPaths && Object.keys(root.collapsedPaths).length > 0)
            root.collapsedPaths = ({})
    }

    // 筛选匹配：自身路径/标题包含关键字，或是包含匹配子项的祖先（保留层级上下文）。
    function filterMatch(pos, filter) {
        var list = root.itemList || []
        var meta = root.rowMeta || []
        var entry = list[pos]
        if (!entry)
            return false
        if (root.pathOf(entry).toLowerCase().indexOf(filter) >= 0)
            return true
        if (String(entry.title || "").toLowerCase().indexOf(filter) >= 0)
            return true
        for (var j = pos + 1; j < meta.length; ++j) {
            if ((meta[j].ancestors || []).indexOf(pos) < 0)
                break
            var child = list[j]
            if (!child)
                continue
            if (root.pathOf(child).toLowerCase().indexOf(filter) >= 0
                    || String(child.title || "").toLowerCase().indexOf(filter) >= 0)
                return true
        }
        return false
    }

    // 某行当前是否显示：筛选时显示命中项及其祖先（忽略折叠，便于直达）；无筛选时隐藏被折叠祖先遮住的子项。
    // 隐藏只影响显示与高度，不改变模型索引，因此手填 ID 草稿与多选都不会丢。
    function rowVisible(pos) {
        var meta = root.rowMeta || []
        if (pos < 0 || pos >= meta.length)
            return false
        var filter = String(root.filterText || "").trim().toLowerCase()
        if (filter.length > 0)
            return root.filterMatch(pos, filter)
        var ancestors = meta[pos].ancestors || []
        for (var a = 0; a < ancestors.length; ++a) {
            var anc = meta[ancestors[a]]
            if (anc && root.isCollapsed(anc.path, ancestors[a]))
                return false
        }
        return true
    }

    // 勾选/取消：目录递归（控制器 selectExport 对目录递归，取消勾选后其中启用的 JAR 恢复仅写清单）；
    // 模组勾选=随包、取消=恢复仅写清单；普通文件/补丁=是否随包。三态目标由 nextCheckState 给出。
    function onRowCheckClicked(pos, rowIndex, entry, checked) {
        if (!root.hasController || root.busy || !entry)
            return
        root.clearFeedback()
        root.controller.selectExport(rowIndex, checked)
    }

    // 模组显式状态：随包 / 仅写清单 / 排除。真实后端用 setExportMode；旧假控制器退化为 selectExport。
    function applyExportMode(rowIndex, comboIndex) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        var modes = ["bundle", "manifest", "exclude"]
        var mode = modes[Number(comboIndex)]
        if (!mode)
            return
        if (root.canSetExportMode()) {
            root.controller.setExportMode(rowIndex, mode)
            return
        }
        root.controller.selectExport(rowIndex, mode === "bundle")
    }

    // 补丁分发权确认说明：默认不选；勾选即作者确认有权分发；敏感/本体内容由后端保证永不打包。
    function patchNote(entry) {
        if (!entry || entry.isPatch !== true)
            return ""
        if (entry.selected === true)
            return qsTrId("pack.export.patchNote.confirmed")
        return qsTrId("pack.export.patchNote.default")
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
        if (root.isPatchEntry(entry))
            return qsTrId("pack.export.kind.patch")
        if (entry.isMod === true)
            return qsTrId("pack.export.kind.mod")
        if (root.isDirEntry(entry))
            return qsTrId("pack.export.kind.directory")
        if (String(entry.path || "").indexOf("mods/") === 0)
            return qsTrId("pack.export.kind.modsFile")
        return qsTrId("pack.export.kind.file")
    }

    function itemTitle(entry) {
        if (!entry)
            return ""
        var title = String(entry.title || "")
        if (title.trim().length > 0)
            return title
        var path = String(entry.path || "")
        if (path.trim().length > 0)
            return path
        return qsTrId("pack.common.unnamedContent")
    }

    // 状态标签沿用旧文案（放入 data / 写入 mods.txt / ID 不完整 / 不导出 / 部分选择），
    // 模组的显式「随包 / 仅写清单 / 排除」状态由行内状态下拉框表达。
    function itemStateLabel(entry, pos) {
        if (!entry)
            return ""
        if (root.isPatchEntry(entry))
            return entry.selected === true ? qsTrId("pack.export.state.bundleToData") : qsTrId("pack.export.state.notExported")
        if (root.isDirEntry(entry)) {
            if (root.isRowPartial(pos, entry))
                return qsTrId("pack.export.state.partialSelection")
            return entry.selected === true ? qsTrId("pack.export.state.bundleToData") : qsTrId("pack.export.state.notExported")
        }
        if (entry.isMod === true) {
            if (entry.selected === true)
                return qsTrId("pack.export.state.bundleToData")
            if (root.modeOf(entry) === "exclude")
                return qsTrId("pack.export.state.notExported")
            return root.idsComplete(entry) ? qsTrId("pack.export.state.writeManifest") : qsTrId("pack.export.state.incompleteIds")
        }
        return entry.selected === true ? qsTrId("pack.export.state.bundleToData") : qsTrId("pack.export.state.notExported")
    }

    function itemStateColor(entry, pos) {
        if (!entry)
            return Kirigami.Theme.neutralTextColor
        if (root.isPatchEntry(entry))
            return entry.selected === true ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor
        if (root.isDirEntry(entry)) {
            if (root.isRowPartial(pos, entry))
                return Kirigami.Theme.neutralTextColor
            return entry.selected === true ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor
        }
        if (entry.isMod === true) {
            if (entry.selected === true)
                return Kirigami.Theme.positiveTextColor
            if (root.modeOf(entry) === "exclude")
                return Kirigami.Theme.neutralTextColor
            return root.idsComplete(entry) ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.negativeTextColor
        }
        return entry.selected === true ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor
    }

    function itemHint(entry, pos) {
        if (!entry)
            return ""
        var inMods = root.pathOf(entry).indexOf("mods/") === 0
        if (root.isPatchEntry(entry))
            return ""
        if (root.isDirEntry(entry)) {
            if (root.isRowPartial(pos, entry))
                return qsTrId("pack.export.hint.dirPartial")
            if (entry.selected === true)
                return inMods ? qsTrId("pack.export.hint.modsDirBundled")
                              : qsTrId("pack.export.hint.dirBundled")
            return inMods ? qsTrId("pack.export.hint.modsDirUnchecked")
                         : qsTrId("pack.export.hint.dirUnchecked")
        }
        if (entry.isMod !== true) {
            if (entry.selected === true)
                return inMods ? qsTrId("pack.export.hint.modsNonJarBundled")
                             : qsTrId("pack.export.hint.fileBundled")
            return qsTrId("pack.export.hint.fileUnchecked")
        }
        var complete = root.idsComplete(entry)
        var mode = root.modeOf(entry)
        if (mode === "exclude")
            return qsTrId("pack.export.hint.excluded")
        if (mode === "bundle" || entry.selected === true) {
            return complete ? qsTrId("pack.export.hint.bundleWithIds")
                            : qsTrId("pack.export.hint.bundleNoIds")
        }
        if (complete)
            return qsTrId("pack.export.hint.manifestOnly")
        return qsTrId("pack.export.hint.manifestIncomplete")
    }

    function itemErrorText(entry) {
        if (!entry || entry.isMod !== true)
            return ""
        var err = String(entry.error || "").trim()
        return err.length > 0 ? qsTrId("pack.export.error.identifyFailed").arg(err) : ""
    }

    function selectionHint() {
        if (!root.hasController)
            return qsTrId("pack.export.error.controllerUnavailable")
        if (!root.infoReady)
            return ""
        if (root.invalidUnselectedCount > 0)
            return qsTrId("pack.export.hint.invalidUnselected").arg(root.invalidUnselectedCount)
        if (root.itemList.length === 0)
            return qsTrId("pack.export.hint.noFiles")
        var parts = []
        parts.push(qsTrId("pack.export.hint.dataCount").arg(root.selectedCount))
        if (root.remoteCount > 0)
            parts.push(qsTrId("pack.export.hint.manifestCount").arg(root.remoteCount))
        if (root.skippedCount > 0)
            parts.push(qsTrId("pack.export.hint.skippedCount").arg(root.skippedCount))
        return parts.join(qsTrId("pack.common.listSeparator")) + qsTrId("pack.common.sentenceEnd")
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
        var name = String(info.name || "")
        var parts = [qsTrId("pack.export.info.instance").arg(name.trim().length > 0 ? name : qsTrId("pack.common.unnamedInstance"))]
        parts.push(qsTrId("pack.common.gameVersion").arg(String(info.minecraft || "?")))
        var loader = String(info.loader || "none")
        if (loader.length === 0 || loader === "none") {
            parts.push(qsTrId("pack.common.loaderVanilla"))
        } else {
            var version = String(info.loaderVersion || "").trim()
            parts.push(qsTrId("pack.common.loader").arg(root.loaderLabel(loader) + (version.length > 0 ? " " + version : "")))
        }
        return parts.join(" · ")
    }

    // 只展示本窗口自己的状态：控制器进度/状态仅在本次任务进行中读取，结束后快照到
    // localMessage / localError；其他窗口任务的状态、错误与结果不会出现在这里。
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

    function clearFeedback() {
        root.setLocalError(null)
        root.setLocalMessage(null)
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
            if (!root.snapshotControllerError() && !accepted)
                root.setLocalError(function() { return qsTrId("pack.export.error.readFailed") })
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
        var cancelled = root.cancelRequested
        if (cancelled) {
            if (err.length > 0)
                root.snapshotControllerError()
            else
                root.setLocalMessage(function() { return qsTrId("pack.common.cancelled") })
            root.localSuccess = false
            root.cancelRequested = false
        } else if (err.length > 0) {
            root.snapshotControllerError()
            root.localSuccess = false
        } else {
            root.snapshotControllerMessage()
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
        root.setLocalError(null)
        root.localSuccess = false
        root.cancelRequested = true
        root.setLocalMessage(function() { return qsTrId("pack.common.cancelRequested") })
        root.controller.cancel()
    }

    function startIdentify() {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        if (!root.infoReady) {
            root.setLocalError(function() { return qsTrId("pack.export.error.identifyWait") })
            return
        }
        root.ownTask = "identify"
        root.ownBusy = true
        var accepted = root.controller.identifyMods()
        if (!root.busy) {
            root.ownBusy = false
            root.ownTask = ""
            if (!root.snapshotControllerError() && !accepted)
                root.setLocalError(function() { return qsTrId("pack.export.error.identifyStart") })
        }
    }

    // 更新某个模组的来源 ID（平台统一小写；空白平台表示未选择）。
    function applyModIds(index, platform, projectId, versionId) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        var cleanPlatform = String(platform || "").trim().toLowerCase()
        var row = Number(index)
        root.controller.setModIds(row, cleanPlatform, String(projectId || "").trim(), String(versionId || "").trim())
        // 控制器已采纳本行输入：清掉本行草稿，让文本回到控制器中的规范值；其他行的未提交输入保留。
        root.clearRowDrafts(row)
    }

    function setAllExportSelected(enabled) {
        if (!root.hasController || root.busy)
            return
        root.clearFeedback()
        // 新控制器提供批量接口（内部递归目录、保持模组减法语义）；旧控制器逐项调用。
        if (typeof root.controller.selectAllExport === "function") {
            root.controller.selectAllExport(enabled)
            return
        }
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
            root.setLocalError(function() { return qsTrId("pack.export.error.exportWait") })
            return
        }
        if (root.invalidUnselectedCount > 0) {
            root.setLocalError(function() { return qsTrId("pack.export.error.invalidUnselected").arg(root.invalidUnselectedCount) })
            return
        }
        var url = String(outputUrl || "").trim()
        if (url.length === 0) {
            root.setLocalError(function() { return qsTrId("pack.export.error.savePathRequired") })
            return
        }
        var info = root.controller.exportInfo || ({})
        var name = String(nameField.text || "").trim() || String(info.name || "").trim()
        if (name.length === 0) {
            root.setLocalError(function() { return qsTrId("pack.export.error.packNameRequired") })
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
            if (!root.snapshotControllerError() && !accepted)
                root.setLocalError(function() { return qsTrId("pack.export.error.exportStart") })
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
        root.setLocalError(null)
        root.localSuccess = true
        root.exportedPath = String(path || "")
        root.setLocalMessage(function() {
            return qsTrId("pack.export.message.exported").arg(root.exportedPath.length > 0 ? root.exportedPath : qsTrId("pack.export.exportedFallback"))
        })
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
        anchors.margins: root.compact ? Kirigami.Units.smallSpacing : Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.smallSpacing

        // ---- 标题与实例信息 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Kirigami.Heading {
                text: qsTrId("pack.export.heading")
                level: 2
                color: Kirigami.Theme.textColor
            }
            Item { Layout.fillWidth: true }
            QQC2.Label {
                objectName: "packExportInstanceInfo"
                visible: text.length > 0
                text: root.infoLine()
                textFormat: Text.PlainText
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
                textFormat: Text.PlainText
                color: root.statusColor()
                text: root.statusLine()
            }
            QQC2.Button {
                objectName: "packExportCancelButton"
                visible: root.busy && root.ownTask.length > 0
                enabled: root.busy && !root.cancelRequested
                text: root.cancelRequested ? qsTrId("pack.common.cancelRequested") : qsTrId("pack.common.cancelTask")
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
            text: qsTrId("pack.export.otherTaskHint")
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
                        QQC2.Label { text: qsTrId("pack.export.form.name"); color: Kirigami.Theme.neutralTextColor }
                        QQC2.TextField {
                            id: nameField
                            objectName: "packExportNameField"
                            Layout.fillWidth: true
                            placeholderText: qsTrId("pack.export.form.name")
                            text: String(root.exportInfoData.name || "")
                            enabled: root.infoReady && !root.busy
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 14
                        spacing: Kirigami.Units.smallSpacing / 2
                        QQC2.Label { text: qsTrId("pack.export.form.version"); color: Kirigami.Theme.neutralTextColor }
                        QQC2.TextField {
                            id: versionField
                            objectName: "packExportVersionField"
                            Layout.fillWidth: true
                            placeholderText: qsTrId("pack.export.form.versionPlaceholder")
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
                        QQC2.Label { text: qsTrId("pack.export.form.icon"); color: Kirigami.Theme.neutralTextColor }
                        QQC2.TextField {
                            id: iconField
                            objectName: "packExportIconField"
                            Layout.fillWidth: true
                            placeholderText: qsTrId("pack.export.form.iconPlaceholder")
                            text: String(root.exportInfoData.icon || "")
                            enabled: root.infoReady && !root.busy
                        }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        visible: !root.compact
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: qsTrId("pack.export.form.iconHint")
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: !root.compact
                    spacing: Kirigami.Units.smallSpacing / 2
                    QQC2.Label { text: qsTrId("pack.export.form.description"); color: Kirigami.Theme.neutralTextColor }
                    QQC2.TextArea {
                        id: descriptionArea
                        objectName: "packExportDescription"
                        Layout.fillWidth: true
                        Layout.preferredHeight: Kirigami.Units.gridUnit * 3.2
                        wrapMode: TextEdit.Wrap
                        placeholderText: qsTrId("pack.export.form.descriptionPlaceholder")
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
                text: Format.formatArgs(qsTrId("pack.export.list.header"), [root.itemList.length, root.selectedCount])
            }
            QQC2.Button {
                objectName: "packIdentifyButton"
                text: root.busy && root.ownTask === "identify" ? qsTrId("pack.export.identify.running") : qsTrId("pack.export.identify.start")
                icon.name: "search"
                QQC2.ToolTip.visible: hovered
                QQC2.ToolTip.text: qsTrId("pack.export.identify.tooltip")
                enabled: root.hasController && root.infoReady && !root.busy && root.modCount > 0
                onClicked: root.startIdentify()
            }
        }
        // 筛选与批量操作：筛选只影响显示，不改变勾选、不丢手填 ID；全选/全不选走控制器批量接口（含目录递归）。
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.infoReady && root.itemList.length > 0
            QQC2.TextField {
                objectName: "packExportFilterField"
                Layout.fillWidth: true
                Layout.minimumWidth: Kirigami.Units.gridUnit * 6
                placeholderText: qsTrId("pack.export.filter.placeholder")
                text: root.filterText
                enabled: root.hasController && root.infoReady
                onTextChanged: {
                    if (root.filterText !== text)
                        root.filterText = text
                }
            }
            QQC2.Button {
                objectName: "packExportSelectAllButton"
                text: qsTrId("pack.common.selectAll")
                flat: true
                enabled: root.hasController && root.infoReady && !root.busy && root.itemList.length > 0
                QQC2.ToolTip.visible: hovered
                QQC2.ToolTip.text: qsTrId("pack.export.selectAll.tooltip")
                onClicked: root.setAllExportSelected(true)
            }
            QQC2.Button {
                objectName: "packExportSelectNoneButton"
                text: qsTrId("pack.common.selectNone")
                flat: true
                enabled: root.hasController && root.infoReady && !root.busy && root.itemList.length > 0
                onClicked: root.setAllExportSelected(false)
            }
            QQC2.Button {
                objectName: "packExportExpandAllButton"
                text: qsTrId("pack.export.row.expand")
                flat: true
                enabled: root.itemList.length > 0
                onClicked: root.expandAllRows()
            }
            QQC2.Button {
                objectName: "packExportCollapseAllButton"
                text: qsTrId("pack.export.row.collapse")
                flat: true
                enabled: root.itemList.length > 0
                onClicked: root.collapseAllRows()
            }
        }
        QQC2.Label {
            objectName: "packExportStaticHint"
            Layout.fillWidth: true
            visible: root.infoReady && root.itemList.length > 0
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            text: root.compact
                  ? qsTrId("pack.export.staticHint.compact")
                  : qsTrId("pack.export.staticHint.full")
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
                            return qsTrId("pack.export.empty.loading")
                        if (root.busy)
                            return qsTrId("pack.export.empty.otherTask")
                        if (root.localError.length > 0)
                            return qsTrId("pack.export.empty.readFailed")
                        if (root.prepared)
                            return qsTrId("pack.export.empty.stale")
                        return qsTrId("pack.export.empty.preparing")
                    }
                    return qsTrId("pack.export.empty.none")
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
                delegate: Item {
                    id: exportRow
                    objectName: "packExportRow-" + rowIndex
                    readonly property var entry: model.rowEntry
                    // rowPos 是列表位置（树结构与筛选按它计算）；rowIndex 是控制器条目索引（对象名与旧测试沿用）。
                    readonly property int rowPos: index
                    readonly property int rowIndex: (entry && entry.index !== undefined && entry.index !== null) ? Number(entry.index) : index
                    readonly property bool isMod: !!entry && entry.isMod === true
                    readonly property bool isDir: root.isDirEntry(entry)
                    readonly property bool isPatch: root.isPatchEntry(entry)
                    readonly property string title: root.itemTitle(entry)
                    readonly property string path: root.pathOf(entry)
                    readonly property string itemError: root.itemErrorText(entry)
                    readonly property bool hasChildren: root.rowHasChildren(rowPos)
                    readonly property bool expanded: root.rowExpanded(path, rowPos)
                    readonly property int checkState: root.rowCheckState(rowPos, entry)
                    readonly property int depth: root.rowMetaAt(rowPos) ? root.rowMetaAt(rowPos).depth : 0
                    // 隐藏行高度为 0 且不显示：筛选/折叠只影响显示，模型索引与手填 ID 草稿保持不变。
                    readonly property bool rowShown: root.rowVisible(rowPos)
                    visible: rowShown
                    width: exportList.width
                    height: rowShown ? card.height + Kirigami.Units.smallSpacing : 0

                    // 委托内输入框用 modProjectField / modVersionField，避免与窗口顶部的整合包版本框 id 重复。
                    function commitIds() {
                        if (!root.hasController || root.busy || !exportRow.isMod)
                            return
                        var choices = root.platformChoices(exportRow.entry)
                        var picked = String(choices[platformBox.currentIndex] || "").trim().toLowerCase()
                        root.applyModIds(exportRow.rowIndex, picked, String(modProjectField.text || "").trim(), String(modVersionField.text || "").trim())
                    }

                    Rectangle {
                        id: card
                        width: parent.width
                        height: exportBody.implicitHeight + Kirigami.Units.smallSpacing * 2
                        radius: Kirigami.Units.cornerRadius
                        color: Kirigami.Theme.alternateBackgroundColor

                    RowLayout {
                        id: exportBody
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: Kirigami.Units.smallSpacing
                        anchors.leftMargin: Kirigami.Units.smallSpacing + exportRow.depth * Math.round(Kirigami.Units.gridUnit * 0.9)
                        spacing: Kirigami.Units.smallSpacing
                        // 展开/折叠三角形：仅目录/有子项的行显示；始终占 24px 保持同级勾选框对齐。
                        Item {
                            Layout.preferredWidth: 24
                            Layout.preferredHeight: 24
                            Layout.alignment: Qt.AlignTop
                            QQC2.Button {
                                objectName: "packExportExpand-" + exportRow.rowIndex
                                anchors.fill: parent
                                visible: exportRow.hasChildren
                                flat: true
                                padding: 0
                                icon.name: exportRow.expanded ? "arrow-down" : "arrow-right"
                                icon.width: 14
                                icon.height: 14
                                enabled: root.hasController && !root.busy
                                Accessible.name: (exportRow.expanded ? qsTrId("pack.export.row.collapsePrefix") : qsTrId("pack.export.row.expandPrefix")) + exportRow.path
                                QQC2.ToolTip.visible: hovered
                                QQC2.ToolTip.text: exportRow.expanded ? qsTrId("pack.export.row.collapseChildren") : qsTrId("pack.export.row.expandChildren")
                                onClicked: root.toggleCollapsed(exportRow.path, exportRow.rowPos)
                            }
                        }
                        // 目录用三态复选（随包 / 半选 / 未选），点击在「随包全部 / 全部取消」间切换；
                        // 模组、普通文件与补丁用二态复选（勾选=随包；模组取消勾选后恢复仅写清单）。
                        QQC2.CheckBox {
                            id: rowCheck
                            objectName: "packExportCheck-" + exportRow.rowIndex
                            Layout.alignment: Qt.AlignTop
                            tristate: exportRow.isDir
                            text: exportRow.isPatch ? qsTrId("pack.export.row.confirmDistributable")
                                  : (exportRow.isDir && exportRow.checkState === Qt.PartiallyChecked ? qsTrId("pack.export.row.partial") : qsTrId("pack.export.row.bundled"))
                            enabled: root.hasController && !root.busy
                            nextCheckState: function() {
                                return exportRow.checkState === Qt.Checked ? Qt.Unchecked : Qt.Checked
                            }
                            onClicked: {
                                root.onRowCheckClicked(exportRow.rowPos, exportRow.rowIndex, exportRow.entry,
                                                       exportRow.isDir ? rowCheck.checkState === Qt.Checked : rowCheck.checked)
                                // 目录点击后立即回到控制器给出的三态：控制器异步刷新或被策略拒绝（如 mods 下只有 .disabled）
                                // 时不会停留在本地点击的假状态；控制器确认后由下面的 Binding 同步到新状态。
                                if (exportRow.isDir)
                                    rowCheck.checkState = root.rowCheckState(exportRow.rowPos, exportRow.entry)
                            }
                            Binding {
                                target: rowCheck
                                property: "checkState"
                                value: exportRow.checkState
                                when: exportRow.isDir
                                restoreMode: Binding.RestoreBindingOrValue
                            }
                            Binding {
                                target: rowCheck
                                property: "checked"
                                value: !!(exportRow.entry && exportRow.entry.selected === true)
                                when: !exportRow.isDir
                                restoreMode: Binding.RestoreBindingOrValue
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing / 2
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                Kirigami.Icon {
                                    source: exportRow.isPatch ? "dialog-warning"
                                            : exportRow.isMod ? "package-x-generic"
                                            : exportRow.isDir ? "folder"
                                            : (exportRow.path.indexOf("mods/") === 0 ? "application-x-archive" : "text-x-generic")
                                    implicitWidth: Kirigami.Units.iconSizes.small
                                    implicitHeight: Kirigami.Units.iconSizes.small
                                }
                                QQC2.Label {
                                    objectName: "packExportTitle-" + exportRow.rowIndex
                                    Layout.fillWidth: true
                                    text: exportRow.title
                                    textFormat: Text.PlainText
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
                                    text: root.itemStateLabel(exportRow.entry, exportRow.rowPos)
                                    color: root.itemStateColor(exportRow.entry, exportRow.rowPos)
                                    font.bold: true
                                }
                            }
                            QQC2.Label {
                                objectName: "packExportPath-" + exportRow.rowIndex
                                Layout.fillWidth: true
                                visible: !exportRow.isPatch && exportRow.path.length > 0 && exportRow.path !== exportRow.title
                                text: exportRow.path
                                textFormat: Text.PlainText
                                color: Kirigami.Theme.neutralTextColor
                                elide: Text.ElideMiddle
                            }
                            QQC2.Label {
                                objectName: "packExportItemError-" + exportRow.rowIndex
                                Layout.fillWidth: true
                                visible: exportRow.itemError.length > 0
                                wrapMode: Text.WordWrap
                                textFormat: Text.PlainText
                                color: Kirigami.Theme.negativeTextColor
                                text: exportRow.itemError
                            }
                            // 模组显式状态「随包 / 仅写清单 / 排除」+ 仅「仅写清单」需要的来源 ID。
                            // 随包不写 mods.txt、仅写清单不随包，二者互斥，不会重复写入清单。
                            Flow {
                                Layout.fillWidth: true
                                visible: exportRow.isMod
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    text: qsTrId("pack.export.mode.label")
                                    color: Kirigami.Theme.neutralTextColor
                                    height: modeBox.height
                                    verticalAlignment: Text.AlignVCenter
                                }
                                QQC2.ComboBox {
                                    id: modeBox
                                    objectName: "packExportMode-" + exportRow.rowIndex
                                    width: Kirigami.Units.gridUnit * 8
                                    model: [qsTrId("pack.export.mode.bundle"), qsTrId("pack.export.mode.manifest"), qsTrId("pack.export.mode.exclude")]
                                    currentIndex: root.modeIndex(exportRow.entry)
                                    enabled: root.hasController && !root.busy
                                    onActivated: function(index) { root.applyExportMode(exportRow.rowIndex, index) }
                                    QQC2.ToolTip.visible: hovered
                                    QQC2.ToolTip.text: qsTrId("pack.export.mode.tooltip")
                                }
                                // 来源 ID 只在「仅写清单」时需要；切到随包/排除时输入框隐藏，未提交草稿仍按行保留。
                                QQC2.ComboBox {
                                    id: platformBox
                                    objectName: "packExportPlatform-" + exportRow.rowIndex
                                    visible: root.modeOf(exportRow.entry) === "manifest"
                                    width: Kirigami.Units.gridUnit * 10
                                    model: root.platformChoiceLabels(exportRow.entry)
                                    currentIndex: root.platformIndex(exportRow.entry)
                                    enabled: root.hasController && !root.busy
                                    onActivated: exportRow.commitIds()
                                }
                                QQC2.TextField {
                                    id: modProjectField
                                    objectName: "packExportProject-" + exportRow.rowIndex
                                    visible: root.modeOf(exportRow.entry) === "manifest"
                                    width: Kirigami.Units.gridUnit * 11
                                    placeholderText: qsTrId("pack.export.project.placeholder")
                                    text: root.idValue(exportRow.entry, "projectId")
                                    enabled: root.hasController && !root.busy
                                    onTextEdited: root.setIdDraft(exportRow.rowIndex, "projectId", text, exportRow.entry)
                                    onEditingFinished: exportRow.commitIds()
                                }
                                QQC2.TextField {
                                    id: modVersionField
                                    objectName: "packExportVersion-" + exportRow.rowIndex
                                    visible: root.modeOf(exportRow.entry) === "manifest"
                                    width: Kirigami.Units.gridUnit * 11
                                    placeholderText: qsTrId("pack.export.versionId.placeholder")
                                    text: root.idValue(exportRow.entry, "versionId")
                                    enabled: root.hasController && !root.busy
                                    onTextEdited: root.setIdDraft(exportRow.rowIndex, "versionId", text, exportRow.entry)
                                    onEditingFinished: exportRow.commitIds()
                                }
                            }
                            QQC2.Label {
                                objectName: "packExportPatchNote-" + exportRow.rowIndex
                                Layout.fillWidth: true
                                visible: exportRow.isPatch
                                wrapMode: Text.WordWrap
                                color: exportRow.entry && exportRow.entry.selected === true
                                       ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor
                                text: root.patchNote(exportRow.entry)
                            }
                            QQC2.Label {
                                objectName: "packExportItemHint-" + exportRow.rowIndex
                                Layout.fillWidth: true
                                visible: !exportRow.isPatch && text.length > 0
                                wrapMode: Text.WordWrap
                                textFormat: Text.PlainText
                                color: (exportRow.isMod && root.modeOf(exportRow.entry) !== "exclude"
                                        && exportRow.entry.selected !== true && !root.idsComplete(exportRow.entry))
                                       ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                                text: root.itemHint(exportRow.entry, exportRow.rowPos)
                            }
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
                text: qsTrId("pack.common.close")
                icon.name: "window-close"
                onClicked: root.close()
            }
            QQC2.Button {
                objectName: "packExportReloadButton"
                text: qsTrId("pack.common.reload")
                icon.name: "view-refresh"
                enabled: root.hasController && !root.busy
                onClicked: root.reload()
            }
            Item { Layout.fillWidth: true }
            QQC2.Label {
                objectName: "packExportLastExported"
                Layout.maximumWidth: Kirigami.Units.gridUnit * 20
                elide: Text.ElideRight
                textFormat: Text.PlainText
                visible: !root.busy && root.exportedPath.length > 0
                text: qsTrId("pack.export.lastExported").arg(root.exportedPath)
                color: Kirigami.Theme.neutralTextColor
            }
            QQC2.Button {
                objectName: "packExportStartButton"
                text: root.busy && root.ownTask === "export" ? qsTrId("pack.export.export.running") : qsTrId("pack.export.export.start")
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
        title: qsTrId("pack.export.saveDialog.title")
        fileMode: FileDialog.SaveFile
        acceptLabel: qsTrId("files.common.save")
        rejectLabel: qsTrId("files.common.cancel")
        defaultSuffix: "7z"
        nameFilters: [qsTrId("pack.export.saveDialog.filter"), qsTrId("pack.common.fileFilter.all")]
        onAccepted: root.exportTo(String(selectedFile))
    }
}