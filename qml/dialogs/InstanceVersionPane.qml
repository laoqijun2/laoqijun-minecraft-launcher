// 版本分区（Prism 风格）：左侧可搜索组件列表（名称 / 版本，带复选框、状态与选中高亮，左下搜索），
// 右侧竖排操作按钮（更改版本 / 上移 / 下移 / 删除 / 回滚上次变更 / 安装 Mod 加载器 / 管理 OptiFine /
// 新增到 Minecraft.jar / 替换 Minecraft.jar / 打开 .minecraft 文件夹 / 打开 libraries 目录 / 重新加载 / 全部下载），
// 底部保留原版本详情、打开版本目录 / 打开实例目录与导出 LQJ 整合包入口；仍经 exportHandler 打开导出窗口。
//
// 数据与操作全部经上下文属性 versionManager（ComponentManager）与 versionInstaller（独立 DownloadController）：
//   manager.info(id) -> {id,name,minecraft,loader,loaderVersion,optiFine,lwjgl,hasRollback,versionDirectory,
//                         instanceDirectory,librariesDirectory,rows:[{key,name,version,enabled,canToggle,canMoveUp,
//                         canMoveDown,canRemove,canChange,detail}],lwjglChoices,localVersions:[{title,path}]}
//   manager.action(id, op, key, value)：toggle/remove/up/down/rollback/reload/patch/replace/lwjgl/localVersion/
//                         openGame/openLibraries/repair；行级操作传所选行 key；patch/replace 的 value 为本地 file URL；
//                         lwjgl 的 value 为目标版本或空串（自动）；localVersion 的 value 为 info.localVersions 的目录。
//   manager.beginInstall/applyInstall/offerAlternatives/chooseAlternative/endInstall/cancel；changed(id) 驱动刷新。
// 缺少 versionManager 时退回旧的 instanceDetails 详情与打开目录行为（旧测试仍可用），安装/行操作置灰并给出原因。
// 任务生命周期：离开版本页（分区销毁）或关闭实例管理窗口时，只释放本分区确实打开且仍由本实例持有的会话；
// 外来的 activeId 绝不释放/取消；manager 已消亡时 Component.onDestruction 不访问它。
// 目标实例运行或准备启动时禁用修改按钮与复选框并显示原因；目录、搜索、刷新与重新加载保持可用。
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

InstancePane {
    id: root
    objectName: "instancePane-version"

    // 由 InstanceWindow 注入：按需创建 PackExportWindow 的回调。
    property var exportHandler: null
    property var details: ({})
    // 当前界面语言：让读取控制器文案/消息快照的绑定在热切换后重算（不依赖业务信号）。
    readonly property string i18nLanguage: (typeof i18n !== "undefined" && i18n !== null) ? String(i18n.language || "") : ""
    // 语言切换后只重取 info() 中已渲染的行/标题；不重跑安装、不重置选择、不改变会话归属。
    onI18nLanguageChanged: root.sync()
    // 局部错误/提示保存“文案工厂 + 原始动态文本 + 所属操作的消息快照”，展示为只读绑定；
    // 切换界面语言后随重译自动刷新：稳定键消息按当前语言重渲染，原始外部文本原样直通。
    property var errorSpec: null
    property string errorRaw: ""
    property var errorSnapshot: null
    readonly property string errorText: {
        var lang = root.i18nLanguage
        if (root.errorSnapshot) return root.renderMessageSnapshot(root.errorSnapshot)
        return root.errorRaw.length > 0 ? root.errorRaw : (root.errorSpec ? root.errorSpec() : "")
    }
    property var noticeSpec: null
    property string noticeRaw: ""
    property var noticeSnapshot: null
    readonly property string notice: {
        var lang = root.i18nLanguage
        if (root.noticeSnapshot) return root.renderMessageSnapshot(root.noticeSnapshot)
        return root.noticeRaw.length > 0 ? root.noticeRaw : (root.noticeSpec ? root.noticeSpec() : "")
    }

    function setError(spec, raw, snapshot) {
        root.errorSpec = spec || null
        root.errorRaw = raw || ""
        root.errorSnapshot = snapshot || null
    }
    function setNotice(spec, raw, snapshot) {
        root.noticeSpec = spec || null
        root.noticeRaw = raw || ""
        root.noticeSnapshot = snapshot || null
    }
    // 控制器状态快照：保留所属操作的稳定消息（token 或稳定键+参数），读取时才按当前语言渲染。
    function renderMessageSnapshot(snapshot) {
        if (!snapshot || typeof snapshot !== "object") return ""
        if (snapshot.token !== undefined && snapshot.token !== null && root.hasManager
                && typeof root.manager.messageText === "function") {
            var tokenText = root.manager.messageText(snapshot.token)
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
    // 取当前控制器对应消息的快照；旧控制器没有 *Message 属性时返回 null，调用方退回一次性文本。
    function controllerMessageSnapshot(kind) {
        if (!root.hasManager) return null
        var value = kind === "error" ? root.manager.errorMessage
                  : (kind === "status" ? root.manager.statusMessage
                  : (kind === "conflict" ? root.manager.conflictReasonMessage : undefined))
        if (!value || typeof value !== "object") return null
        // 复制为普通 JS 快照；不复用可能随后被控制器清空的属性对象引用。
        if (value.token !== undefined && value.token !== null)
            return { token: value.token, text: value.text !== undefined && value.text !== null ? String(value.text) : "" }
        return null
    }
    // 只捕获属于本实例的控制器消息：其他实例的错误/状态/冲突绝不存成本实例的局部消息。
    function ownedMessageSnapshot(kind) {
        if (!root.hasManager) return null
        var owner = kind === "error" ? String(root.manager.errorOwnerId || "")
                  : (kind === "status" ? String(root.manager.statusOwnerId || "")
                  : String(root.manager.conflictOwnerId || ""))
        if (owner.length > 0) return owner === root.instanceId ? root.controllerMessageSnapshot(kind) : null
        if (root.managerActiveId !== "" && root.managerActiveId !== root.instanceId) return null
        return root.controllerMessageSnapshot(kind)
    }

    // ---- 视图本地状态（不持久化；业务状态全部来自 manager / controller） ----
    property string selectedKey: ""
    property string searchText: ""
    property var infoData: ({})
    property bool installOpen: false
    property string installMode: "change"
    // 本分区确实打开且仍持有的安装会话（只释放这一份；外来的 activeId 绝不释放/取消）。
    property bool sessionOwned: false
    property string sessionOwnerId: ""
    // 行操作冲突时的备选选择：控制器给出有依据的候选后，玩家选中并确认才调整（仍需显式应用）。
    property bool paneAlternativesOpen: false
    property int paneSelectedAlt: 0

    // 上下文属性：versionManager（ComponentManager）与 versionInstaller（独立 DownloadController）。
    readonly property var manager: (typeof versionManager !== "undefined" && versionManager !== null) ? versionManager : null
    readonly property var installer: (typeof versionInstaller !== "undefined" && versionInstaller !== null) ? versionInstaller : null
    readonly property bool hasManager: root.manager !== null && typeof root.manager.info === "function" && typeof root.manager.action === "function"
    readonly property bool managerBusy: root.hasManager && root.manager.busy === true
    readonly property string managerActiveId: root.hasManager ? String(root.manager.activeId || "") : ""
    // 目标实例正在运行或准备启动：与 InstancePane.gameRunning 对齐，并覆盖启动准备阶段
    // runningInstanceId 为空时的目标判断（与 InstancesPage.selectedPreparing 同口径）。
    // 只针对本实例；其他实例运行/准备不由本分区禁用（后端守卫会另行拒绝写入）。
    readonly property string launchState: root.controller ? String(root.controller.launchState || "") : ""
    readonly property bool launchPreparing: root.launchState === "preparing"
    readonly property bool targetStarting: {
        if (!root.launchPreparing || !root.controller) return false
        var runningId = root.controller.runningInstanceId
        if (typeof runningId === "string" && runningId.length > 0)
            return runningId === root.instanceId
        return true
    }
    readonly property bool launchBlocked: root.gameRunning || root.targetStarting
    readonly property string launchBlockedReason: {
        if (!root.launchBlocked) return ""
        if (root.launchPreparing) return qsTrId("version.blocked.preparing")
        return qsTrId("version.blocked.running")
    }
    // 跨窗口消息按稳定实例 id 隔离：owner 匹配本实例才显示；旧控制器没有 owner 时退回 activeId 判断。
    // 文案优先按消息快照 token 重渲染；语言切换由 i18nLanguage 触发重算，不依赖业务信号。
    readonly property string managerError: {
        if (!root.hasManager) return ""
        var lang = root.i18nLanguage
        var owner = String(root.manager.errorOwnerId || "")
        if (owner.length > 0 && owner !== root.instanceId) return ""
        if (owner.length === 0 && root.managerActiveId !== "" && root.managerActiveId !== root.instanceId) return ""
        var snapshot = root.controllerMessageSnapshot("error")
        if (snapshot) return root.renderMessageSnapshot(snapshot)
        return String(root.manager.error || "")
    }
    readonly property string managerStatus: {
        if (!root.hasManager) return ""
        var lang = root.i18nLanguage
        var owner = String(root.manager.statusOwnerId || "")
        if (owner.length > 0 && owner !== root.instanceId) return ""
        if (owner.length === 0 && root.managerActiveId !== "" && root.managerActiveId !== root.instanceId) return ""
        var snapshot = root.controllerMessageSnapshot("status")
        if (snapshot) return root.renderMessageSnapshot(snapshot)
        return String(root.manager.status || "")
    }
    // 本实例的冲突原因（已按归属过滤并优先用快照重渲染）。
    readonly property string managerConflictReason: {
        if (!root.hasManager) return ""
        var lang = root.i18nLanguage
        var owner = String(root.manager.conflictOwnerId || "")
        if (owner.length > 0 && owner !== root.instanceId) return ""
        var snapshot = root.controllerMessageSnapshot("conflict")
        if (snapshot) return root.renderMessageSnapshot(snapshot)
        return String(root.manager.conflictReason || "")
    }
    // 兼容候选只属于发起冲突的实例：别的实例的候选既不展示也不可采用（候选过期或归属不符时同样隐藏）。
    readonly property var alternatives: {
        if (!root.hasManager || !root.manager.alternatives) return []
        var lang = root.i18nLanguage
        var list = root.manager.alternatives
        var owner = String(root.manager.alternativesOwnerId || "")
        if (owner.length > 0) return owner === root.instanceId ? list : []
        if (root.managerActiveId !== "" && root.managerActiveId !== root.instanceId) return []
        return list
    }
    // 冲突说明只取本实例的冲突原因；B 的错误消息不得挤进 A 的候选说明。
    readonly property string conflictReasonText: {
        if (!root.hasManager) return ""
        var lang = root.i18nLanguage
        var owner = String(root.manager.conflictOwnerId || "")
        if (owner.length > 0) return owner === root.instanceId ? root.managerConflictReason : ""
        return root.displayError
    }
    readonly property string displayError: root.errorText.length > 0 ? root.errorText : root.managerError
    readonly property string displayStatus: root.notice.length > 0 ? root.notice : root.managerStatus
    // 无候选的冲突保留现状：只有归属本实例的明确冲突原因与控制器当前错误一致、
    // 且没有兼容候选时，控制器状态才优先于普通操作错误；其余情况始终先展示错误/限制说明。
    readonly property bool conflictRetained: {
        var lang = root.i18nLanguage
        if (!root.hasManager || root.alternatives.length > 0 || root.managerStatus.length === 0) return false
        var owner = String(root.manager.conflictOwnerId || "")
        if (owner.length === 0 || owner !== root.instanceId) return false
        var reason = root.managerConflictReason
        if (reason.length === 0) return false
        // 本分区的局部错误（如运行中/忙碌/文件无效）必须先于冲突状态展示；
        // action 失败时 errorText 只是控制器错误的镜像，此时仍可展示保留现状的冲突说明。
        if (root.errorText.length > 0 && root.errorText !== root.managerError) return false
        return root.managerError.length > 0 && root.managerError === reason
    }
    // 候选说明已被另一个实例的状态覆盖时，仍按本实例的冲突原因与候选还原可读的冲突说明。
    readonly property string conflictStatusText: root.displayStatus.length > 0 ? root.displayStatus
        : (root.conflictReasonText.length > 0
           ? qsTrId("version.conflict.status").arg(root.conflictReasonText)
           : "")
    // 行操作冲突且控制器给出有依据备选时，在主视图内展示冲突说明与「换成兼容版本」。
    readonly property bool conflictVisible: root.hasManager && !root.installOpen && root.alternatives.length > 0
                                             && root.conflictReasonText.length > 0
    // 语言切换只重渲染既有文本：错误/候选值本身仍存在时，不把玩家已展开的候选选择重置。
    property string lastShownManagerError: ""
    property bool lastHadAlternatives: false
    onManagerErrorChanged: {
        var current = root.managerError
        if (current.length === 0 && root.lastShownManagerError.length > 0) {
            root.paneAlternativesOpen = false
            root.paneSelectedAlt = 0
        }
        root.lastShownManagerError = current
    }
    onAlternativesChanged: {
        var has = root.alternatives.length > 0
        if (!has && root.lastHadAlternatives) {
            root.paneAlternativesOpen = false
            root.paneSelectedAlt = 0
        }
        root.lastHadAlternatives = has
    }

    // ---- manager.info(id) 派生数据 ----
    readonly property bool hasInfo: root.infoData !== null && root.infoData !== undefined
                                 && root.infoData.id !== undefined && root.infoData.id !== null
                                 && String(root.infoData.id).length > 0
    readonly property var rows: root.hasInfo && root.infoData.rows ? root.infoData.rows : []
    readonly property var lwjglChoices: root.hasInfo && root.infoData.lwjglChoices ? root.infoData.lwjglChoices : []
    readonly property var localVersions: root.hasInfo && root.infoData.localVersions ? root.infoData.localVersions : []
    readonly property var selectedRow: {
        for (var i = 0; i < root.rows.length; ++i) {
            if (String(root.rows[i].key) === root.selectedKey) return root.rows[i]
        }
        return null
    }
    readonly property var filteredRows: {
        var needle = root.searchText.trim().toLowerCase()
        if (needle.length === 0) return root.rows
        var out = []
        for (var i = 0; i < root.rows.length; ++i) {
            var row = root.rows[i]
            var hay = [String(row.key || ""), String(row.name || ""), String(row.version || ""), String(row.detail || "")].join(" ").toLowerCase()
            if (hay.indexOf(needle) >= 0) out.push(row)
        }
        return out
    }
    readonly property real versionColumnWidth: Math.max(Math.round(Kirigami.Units.gridUnit * 4.6),
                                                       Math.min(Math.round(Kirigami.Units.gridUnit * 6.4),
                                                                Math.round(listCard.width * 0.36)))

    // ---- 版本详情：优先 manager.info，缺失时退回旧 instanceDetails 字段（objectName 兼容） ----
    readonly property string name: root.hasInfo && root.infoData.name ? String(root.infoData.name)
                                : (root.details && root.details.name ? String(root.details.name) : "")
    readonly property string groupName: root.details && root.details.group ? String(root.details.group) : ""
    readonly property string iconName: root.details && root.details.icon ? String(root.details.icon) : ""
    readonly property string gameVersion: root.hasInfo && root.infoData.minecraft ? String(root.infoData.minecraft)
                                        : (root.details && root.details.gameVersion ? String(root.details.gameVersion) : "")
    readonly property string loaderText: {
        if (root.hasInfo) {
            // 行里的加载器版本已是展示文本（如「Fabric Loader 0.15.11」「未安装（已禁用）」）。
            var loaderRow = null
            for (var i = 0; i < root.rows.length; ++i) {
                if (String(root.rows[i].key) === "loader") loaderRow = root.rows[i]
            }
            var rowVersion = loaderRow ? String(loaderRow.version || "") : ""
            // 是否已安装看行状态（enabled/canRemove），不比对展示文本「未安装」。
            if (loaderRow && (loaderRow.enabled === true || loaderRow.canRemove === true) && rowVersion.length > 0)
                return rowVersion
            var l = String(root.infoData.loader || "")
            var lv = String(root.infoData.loaderVersion || "")
            if (l === "" || l === "none") return qsTrId("version.loader.vanilla")
            return lv.length > 0 ? l + " " + lv : l
        }
        return root.details && root.details.loaderText ? String(root.details.loaderText) : ""
    }
    readonly property string versionDirectory: root.hasInfo && root.infoData.versionDirectory ? String(root.infoData.versionDirectory)
                                            : (root.details && root.details.versionDirectory ? String(root.details.versionDirectory) : "")
    readonly property string directory: root.hasInfo && root.infoData.instanceDirectory ? String(root.infoData.instanceDirectory)
                                      : (root.details && root.details.directory ? String(root.details.directory) : "")
    readonly property string javaText: root.details && root.details.javaText ? String(root.details.javaText) : ""
    readonly property string javaChoice: root.details && root.details.javaChoice ? String(root.details.javaChoice) : ""

    // ---- 操作可用性（禁用时给出原因；基础 Minecraft 与必要 LWJGL 的删除被禁用） ----
    readonly property string baseDisabledReason: {
        if (!root.hasManager) return qsTrId("version.error.managerUnavailable")
        if (root.instanceId.length === 0) return qsTrId("version.error.instanceIdEmpty")
        if (root.managerBusy) return qsTrId("version.error.busy")
        return ""
    }
    // 会写入实例或安装器的操作额外受运行/准备启动限制；目录、搜索、刷新与重新加载保持可用。
    readonly property string modifyBlockedReason: {
        if (root.baseDisabledReason.length > 0) return root.baseDisabledReason
        if (root.launchBlocked) return root.launchBlockedReason
        return ""
    }
    readonly property bool anyReady: root.hasManager && !root.managerBusy && root.instanceId.length > 0
    readonly property bool canModify: root.anyReady && !root.launchBlocked
    readonly property bool canOpenInstall: root.canModify
    readonly property bool canMoveUp: root.canModify && root.selectedRow !== null && root.selectedRow.canMoveUp === true
    readonly property bool canMoveDown: root.canModify && root.selectedRow !== null && root.selectedRow.canMoveDown === true
    readonly property bool canDelete: root.canModify && root.selectedRow !== null && root.selectedRow.canRemove === true
    readonly property bool canRollback: root.canModify && root.hasInfo && root.infoData.hasRollback === true
    readonly property bool canPatch: root.canModify
    readonly property bool canReplace: root.canModify
    readonly property bool canOpenGame: root.anyReady
    readonly property bool canOpenLibraries: root.anyReady
    readonly property bool canReload: root.anyReady
    readonly property bool canRepair: root.canModify

    readonly property string moveUpReason: {
        if (root.modifyBlockedReason.length > 0) return root.modifyBlockedReason
        if (root.selectedRow === null) return qsTrId("version.error.selectRowFirst")
        if (root.selectedRow.canMoveUp !== true) return qsTrId("version.error.moveUpFirst").arg(root.rowLabel(root.selectedRow))
        return ""
    }
    readonly property string moveDownReason: {
        if (root.modifyBlockedReason.length > 0) return root.modifyBlockedReason
        if (root.selectedRow === null) return qsTrId("version.error.selectRowFirst")
        if (root.selectedRow.canMoveDown !== true) return qsTrId("version.error.moveDownLast").arg(root.rowLabel(root.selectedRow))
        return ""
    }
    readonly property string deleteReason: {
        if (root.modifyBlockedReason.length > 0) return root.modifyBlockedReason
        if (root.selectedRow === null) return qsTrId("version.error.selectRowFirst")
        if (root.selectedRow.canRemove !== true) {
            var key = String(root.selectedRow.key || "")
            var detail = root.selectedRow.detail !== undefined && root.selectedRow.detail !== null ? String(root.selectedRow.detail) : ""
            if (key === "minecraft" || key === "lwjgl")
                return detail.length > 0 ? qsTrId("version.error.deleteBaseWithDetail").arg(detail) : qsTrId("version.error.deleteBaseNoDetail")
            return detail.length > 0 ? Format.formatArgs(qsTrId("version.error.deleteRowWithDetail"), [root.rowLabel(root.selectedRow), detail]) : qsTrId("version.error.deleteRowNoDetail").arg(root.rowLabel(root.selectedRow))
        }
        return ""
    }
    readonly property string rollbackReason: {
        if (root.modifyBlockedReason.length > 0) return root.modifyBlockedReason
        if (!root.hasInfo || root.infoData.hasRollback !== true) return qsTrId("version.error.noRollback")
        return ""
    }
    readonly property string installDisabledReason: root.modifyBlockedReason
    readonly property string patchReason: root.modifyBlockedReason
    readonly property string replaceReason: root.modifyBlockedReason
    readonly property string openGameReason: root.baseDisabledReason
    readonly property string openLibrariesReason: root.baseDisabledReason
    readonly property string reloadReason: root.baseDisabledReason
    readonly property string repairReason: root.modifyBlockedReason

    readonly property string actionHint: {
        if (root.baseDisabledReason.length > 0) return root.baseDisabledReason
        if (root.launchBlocked) return root.launchBlockedReason
        if (root.selectedRow === null) return qsTrId("version.hint.selectRow")
        var detail = root.selectedRow.detail !== undefined && root.selectedRow.detail !== null ? String(root.selectedRow.detail) : ""
        var state = root.selectedRow.enabled === true ? qsTrId("version.state.enabled") : qsTrId("version.state.disabled")
        return detail.length > 0
            ? Format.formatArgs(qsTrId("version.hint.selectedWithDetail"), [root.rowLabel(root.selectedRow), state, detail])
            : Format.formatArgs(qsTrId("version.hint.selected"), [root.rowLabel(root.selectedRow), state])
    }

    readonly property var lwjglOptions: {
        var list = [{ value: "", label: qsTrId("version.lwjgl.auto") }]
        var seen = { "": true }
        var choices = root.lwjglChoices || []
        for (var i = 0; i < choices.length; ++i) {
            var v = String(choices[i])
            if (!seen[v]) { seen[v] = true; list.push({ value: v, label: v }) }
        }
        var current = root.hasInfo && root.infoData.lwjgl ? String(root.infoData.lwjgl) : ""
        if (current.length > 0 && !seen[current]) list.push({ value: current, label: current })
        return list
    }

    // ---- 小工具 ----
    function rowLabel(row) {
        if (!row) return qsTrId("version.row.fallbackName")
        var value = row.name !== undefined && row.name !== null && String(row.name).length > 0 ? String(row.name)
                    : String(row.key || qsTrId("version.row.fallbackName"))
        return value
    }
    function rowStatusText(row) {
        if (!row) return ""
        var detail = row.detail !== undefined && row.detail !== null ? String(row.detail) : ""
        if (detail.length > 0) return detail
        return row.enabled === true ? qsTrId("version.state.enabled") : qsTrId("version.state.disabled")
    }
    function rowStatusColor(row, selected) {
        if (selected) return Kirigami.Theme.highlightedTextColor
        // 行数据只有展示用 detail，没有可判定严重级别的结构字段；不解析译文，统一用中性色。
        return Kirigami.Theme.neutralTextColor
    }
    function lwjglIndex(row) {
        var current = root.hasInfo && root.infoData.lwjgl ? String(root.infoData.lwjgl)
                      : (row && row.version !== undefined && row.version !== null ? String(row.version) : "")
        var opts = root.lwjglOptions
        for (var i = 0; i < opts.length; ++i) {
            if (opts[i].value === current) return i
        }
        return 0
    }

    // ---- 与 manager / controller 同步 ----
    function sync() {
        var keepY = componentList ? componentList.contentY : 0
        var next = ({})
        if (root.hasManager && root.instanceId.length > 0) {
            var data = root.manager.info(root.instanceId)
            if (data && data.id !== undefined && data.id !== null && String(data.id).length > 0)
                next = data
        }
        var legacy = ({})
        if (root.controller && typeof root.controller.instanceDetails === "function" && root.instanceId.length > 0) {
            var info = root.controller.instanceDetails(root.instanceId)
            if (info && info.id !== undefined && info.id !== null && String(info.id).length > 0)
                legacy = info
        }
        root.details = legacy
        // 列表模型是 JS 数组：内容变化会重建行。无变化时保留旧引用避免无谓重建；
        // 有变化时记住滚动位置，重建后恢复，避免列表跳回顶部。
        var same = false
        try { same = JSON.stringify(next) === JSON.stringify(root.infoData) } catch (e) { same = false }
        if (!same) {
            root.infoData = next
            Qt.callLater(function() {
                if (!componentList) return
                var maxY = Math.max(0, componentList.contentHeight - componentList.height)
                componentList.contentY = Math.min(Math.max(0, keepY), maxY)
            })
        }
        var list = next && next.rows ? next.rows : []
        if (list.length > 0) {
            var found = false
            for (var i = 0; i < list.length; ++i) {
                if (String(list[i].key) === root.selectedKey) { found = true; break }
            }
            if (!found) {
                var preferred = ""
                for (var j = 0; j < list.length; ++j) {
                    if (String(list[j].key) === "minecraft") { preferred = "minecraft"; break }
                }
                root.selectedKey = preferred.length > 0 ? preferred : String(list[0].key || "")
            }
        } else {
            root.selectedKey = ""
        }
    }
    function refresh() {
        root.setError(null)
        root.setNotice(null)
        root.paneAlternativesOpen = false
        root.paneSelectedAlt = 0
        root.sync()
    }
    function selectRow(key) {
        var k = key !== undefined && key !== null ? String(key) : ""
        if (k.length > 0 && root.selectedKey !== k) root.selectedKey = k
    }

    // 运行/准备启动时禁止的写入型 action；reload/openGame/openLibraries 只读，保持可用。
    readonly property var modifyingOps: ["toggle", "remove", "up", "down", "rollback", "patch", "replace", "lwjgl", "localVersion", "repair"]

    // 统一 action 入口：成功返回 true；失败把原因展示在 versionStatusLabel。
    function runAction(op, key, value) {
        root.setError(null)
        root.setNotice(null)
        root.paneAlternativesOpen = false
        root.paneSelectedAlt = 0
        if (!root.hasManager) {
            root.setError(function() { return qsTrId("version.error.managerUnavailable") })
            return false
        }
        if (root.instanceId.length === 0) {
            root.setError(function() { return qsTrId("version.error.instanceIdEmpty") })
            return false
        }
        // 操作层兜底：目标实例运行/准备启动时，即使绕过禁用控件直接调用也不写入。
        if (root.launchBlocked && root.modifyingOps.indexOf(String(op || "")) >= 0) {
            root.setError(function() { return root.launchBlockedReason })
            return false
        }
        if (root.managerBusy) {
            root.setError(function() { return qsTrId("version.error.busy") })
            return false
        }
        var k = key !== undefined && key !== null ? String(key) : ""
        var v = value !== undefined && value !== null ? String(value) : ""
        var ok = root.manager.action(root.instanceId, String(op || ""), k, v)
        if (!ok) {
            // 失败原因保存控制器的稳定消息快照（token），语言切换后按当前语言重渲染；
            // 仅捕获归属本实例的错误，其他实例的错误不存成本分区的局部错误。
            var errorSnapshot = root.ownedMessageSnapshot("error")
            var reason = errorSnapshot ? root.renderMessageSnapshot(errorSnapshot) : root.managerError
            var reasonFromRow = false
            // 行操作被拒绝且控制器未给出原因时，用同一行的删除限制说明兜底，避免被旧状态覆盖。
            if (reason.length === 0 && String(op || "") === "remove" && root.selectedRow !== null
                && String(root.selectedRow.key || "") === k && root.deleteReason.length > 0) {
                reason = root.deleteReason
                reasonFromRow = true
            }
            if (reasonFromRow)
                root.setError(function() { return root.deleteReason })
            else if (errorSnapshot)
                root.setError(null, "", errorSnapshot)
            else
                root.setError(reason.length > 0 ? null : function() { return qsTrId("version.error.actionNoEffect") }, reason)
            root.sync()
            return false
        }
        root.setError(null)
        if (op !== "openGame" && op !== "openLibraries") root.sync()
        return true
    }

    function toggleRow(key) {
        if (root.managerBusy) return false
        return root.runAction("toggle", key, "")
    }
    function moveUp() {
        if (root.selectedRow === null) return false
        return root.runAction("up", root.selectedRow.key, "")
    }
    function moveDown() {
        if (root.selectedRow === null) return false
        return root.runAction("down", root.selectedRow.key, "")
    }
    function deleteSelected() {
        if (root.selectedRow === null) return false
        return root.runAction("remove", root.selectedRow.key, "")
    }
    function rollback() {
        var ok = root.runAction("rollback", "", "")
        if (ok) root.setNotice(function() { return qsTrId("version.notice.rolledBack") })
        return ok
    }
    function reloadComponents() {
        var ok = root.runAction("reload", "", "")
        if (ok) root.setNotice(function() { return qsTrId("version.notice.reloaded") })
        return ok
    }
    function repairAll() {
        return root.runAction("repair", "", "")
    }
    function openGameFolder() {
        return root.runAction("openGame", "", "")
    }
    function openLibrariesFolder() {
        return root.runAction("openLibraries", "", "")
    }
    function chooseLwjgl(value) {
        var v = value !== undefined && value !== null ? String(value) : ""
        return root.runAction("lwjgl", "lwjgl", v)
    }
    // ---- 行操作冲突：「换成兼容版本」由控制器核对并给出有依据的候选；玩家确认才调整（安装选择/会话），
    // 之后打开安装面板让玩家显式点击「安装并应用」，不会自动写入实例。 ----
    function refreshPaneAlternatives() {
        if (!root.hasManager || typeof root.manager.offerAlternatives !== "function") {
            root.setError(function() { return qsTrId("version.error.noAlternatives") })
            return false
        }
        if (root.launchBlocked) {
            root.setError(function() { return root.launchBlockedReason })
            return false
        }
        var ok = root.manager.offerAlternatives(root.instanceId)
        var list = root.manager.alternatives ? root.manager.alternatives : []
        if (ok && list.length > 0) {
            root.paneSelectedAlt = 0
            root.paneAlternativesOpen = true
            return true
        }
        root.paneAlternativesOpen = false
        if (root.managerError.length > 0)
            root.setNotice(function() { return qsTrId("version.notice.noProvableAlternative") })
        else if (root.managerStatus.length > 0)
            root.setNotice(function() { return root.managerStatus })
        return false
    }
    function confirmPaneAlternative() {
        if (!root.hasManager || typeof root.manager.chooseAlternative !== "function") {
            root.setError(function() { return qsTrId("version.error.cannotChooseAlternative") })
            return false
        }
        if (root.launchBlocked) {
            root.setError(function() { return root.launchBlockedReason })
            return false
        }
        if (root.paneSelectedAlt < 0 || root.paneSelectedAlt >= root.alternatives.length) {
            root.setError(function() { return qsTrId("version.error.chooseAlternativeFirst") })
            return false
        }
        root.setError(null)
        root.setNotice(null)
        var ok = root.manager.chooseAlternative(root.instanceId, root.paneSelectedAlt)
        if (!ok) {
            var errorSnapshot = root.ownedMessageSnapshot("error")
            var reason = errorSnapshot ? root.renderMessageSnapshot(errorSnapshot) : root.managerError
            if (errorSnapshot)
                root.setError(null, "", errorSnapshot)
            else
                root.setError(reason.length > 0 ? null : function() { return qsTrId("version.error.alternativeNotAdopted") }, reason)
            return false
        }
        root.paneAlternativesOpen = false
        root.paneSelectedAlt = 0
        // 控制器会为备选打开安装会话并调整 versionInstaller 选择；直接进入安装面板（不能再 beginInstall，
        // 那会重置预选、丢掉刚确认的候选）。仍需玩家在面板里显式点击「安装并应用」。
        if (root.managerActiveId === root.instanceId) {
            if (!root.openInstallPanel("change", true)) {
                root.sync()
                return false
            }
        } else {
            root.sync()
        }
        return true
    }
    function cancelPaneAlternatives() {
        root.paneAlternativesOpen = false
        root.paneSelectedAlt = 0
    }

    // 新增补丁：key 传空串（由 manager 追加 patch:N）；替换 Minecraft.jar：key 为 replacement 行。
    function applyLocalFile(op, url) {
        var u = url !== undefined && url !== null ? String(url) : ""
        if (u.length === 0) {
            root.setError(function() { return qsTrId("version.error.noLocalFile") })
            return false
        }
        var ok = op === "replace" ? root.runAction("replace", "replacement", u)
                                    : root.runAction("patch", "", u)
        if (ok) root.setNotice(function() { return op === "replace" ? qsTrId("version.notice.replacementSet") : qsTrId("version.notice.patchAdded") })
        return ok
    }

    // ---- 安装会话：beginInstall 打开面板；退出（返回）时 endInstall 释放；面板由 Loader 按需加载 ----
    // alreadyActive=true 用于「换成兼容版本」确认后：控制器已为该实例打开会话并调整好安装选择，
    // 不能再调用 beginInstall（会重置预选、丢掉刚确认的候选）。
    function openInstallPanel(mode, alreadyActive) {
        root.setError(null)
        root.setNotice(null)
        root.paneAlternativesOpen = false
        root.paneSelectedAlt = 0
        if (!root.hasManager || typeof root.manager.beginInstall !== "function") {
            root.setError(function() { return qsTrId("version.error.managerUnavailableInstall") })
            return false
        }
        if (root.installOpen) {
            root.installMode = String(mode || "change")
            return true
        }
        if (root.launchBlocked) {
            root.setError(function() { return root.launchBlockedReason })
            return false
        }
        if (!alreadyActive) {
            if (root.managerBusy) {
                root.setError(root.baseDisabledReason.length > 0 ? function() { return root.baseDisabledReason } : function() { return qsTrId("version.error.busy") })
                return false
            }
            var ok = root.manager.beginInstall(root.instanceId)
            if (!ok) {
                var errorSnapshot = root.ownedMessageSnapshot("error")
                var reason = errorSnapshot ? root.renderMessageSnapshot(errorSnapshot) : root.managerError
                if (errorSnapshot)
                    root.setError(null, "", errorSnapshot)
                else
                    root.setError(reason.length > 0 ? null : function() { return qsTrId("version.error.installStartFailed") }, reason)
                return false
            }
        } else if (root.managerActiveId !== root.instanceId) {
            // 备选路径：控制器已为本实例打开会话才可直接进入；外来的会话绝不接管。
            root.setError(function() { return qsTrId("version.error.foreignSession") })
            return false
        }
        // 只有成功取得/确认本实例的会话后才记为自有；退出或销毁时只释放这一份。
        root.sessionOwned = true
        root.sessionOwnerId = root.instanceId
        root.installMode = String(mode || "change")
        root.installOpen = true
        return true
    }
    function beginInstall(mode) {
        return root.openInstallPanel(mode, false)
    }
    function configureInstallPanel(item) {
        if (!item) return
        item.manager = root.manager
        item.installer = root.installer
        item.instanceId = root.instanceId
        item.info = root.infoData
        item.mode = root.installMode
        // 目标实例运行/准备启动状态实时传给面板；面板据此禁用修改、取消与共享安装器选择并显示原因。
        item.launchBlocked = Qt.binding(function() { return root.launchBlocked })
        item.launchBlockedReason = Qt.binding(function() { return root.launchBlockedReason })
        item.closeRequested.connect(root.closeInstall)
        item.localVersionRequested.connect(root.useLocalVersion)
    }
    // 只释放本分区确实打开且仍由本实例持有的会话；销毁时 manager 可能已消亡（此时为 null），不得访问它。
    function releaseOwnedSession() {
        if (!root.sessionOwned) return false
        var owner = root.sessionOwnerId.length > 0 ? root.sessionOwnerId : root.instanceId
        root.sessionOwned = false
        root.sessionOwnerId = ""
        if (owner.length === 0) return false
        var released = false
        try {
            if (typeof versionManager !== "undefined" && versionManager !== null
                    && typeof versionManager.endInstall === "function"
                    && String(versionManager.activeId || "") === owner) {
                versionManager.endInstall(owner)
                released = true
            }
        } catch (e) {
            released = false
        }
        return released
    }
    function closeInstall() {
        // 记下退出前的终态说明（如「已应用更改」），endInstall 释放会话后仍在主界面提示。
        // 保存管理器的消息快照 token：退出后当前状态虽被释放，语言切换仍能按当前语言重渲染。
        var keepSnapshot = (root.managerError.length === 0 && !root.managerBusy) ? root.ownedMessageSnapshot("status") : null
        var keepNotice = (root.managerError.length === 0 && !root.managerBusy) ? root.managerStatus : ""
        if (root.installOpen) root.releaseOwnedSession()
        root.installOpen = false
        if (keepSnapshot)
            root.setNotice(null, "", keepSnapshot)
        else
            root.setNotice(null, keepNotice)
        root.sync()
    }
    // 本地版本切换不属于安装会话：先释放本实例自己的会话，再按 action localVersion 切换。
    function useLocalVersion(path) {
        root.setError(null)
        root.setNotice(null)
        var p = path !== undefined && path !== null ? String(path) : ""
        if (p.length === 0) {
            root.setError(function() { return qsTrId("version.error.localVersionEmpty") })
            return false
        }
        if (root.launchBlocked) {
            root.setError(function() { return root.launchBlockedReason })
            return false
        }
        if (root.managerActiveId.length > 0 && root.managerActiveId !== root.instanceId) {
            root.setError(function() { return qsTrId("version.error.foreignSession") })
            return false
        }
        root.releaseOwnedSession()
        root.installOpen = false
        var ok = root.runAction("localVersion", "minecraft", p)
        if (ok) root.setNotice(function() { return qsTrId("version.notice.localVersionUsed") })
        return ok
    }

    // 旧的打开目录入口保持原行为（经 instanceFiles），objectName 兼容。
    function openVersionDirectory() {
        if (!root.files) return
        if (!root.files.openVersionFolder(root.instanceId))
            root.setFileError("")
    }
    function openInstanceDirectory() {
        if (!root.files) return
        if (!root.files.openFolder(root.instanceId, ""))
            root.setFileError("")
    }
    function requestExport() {
        if (typeof root.exportHandler === "function")
            root.exportHandler()
    }

    onInstanceIdChanged: {
        // 分区切换到另一个实例：只释放旧实例自己的会话，清掉上一实例的局部提示/候选选择，再按新实例刷新。
        if (root.sessionOwned) root.releaseOwnedSession()
        root.installOpen = false
        root.setError(null)
        root.setNotice(null)
        root.paneAlternativesOpen = false
        root.paneSelectedAlt = 0
        root.sync()
    }
    Component.onCompleted: {
        root.lastShownManagerError = root.managerError
        root.lastHadAlternatives = root.alternatives.length > 0
        root.sync()
    }
    Component.onDestruction: {
        // 离开版本页（分区销毁）或关闭实例管理窗口：释放本实例确实打开且仍持有的会话，避免锁住其他实例。
        // manager 随进程退出先销毁时 root.manager/versionManager 为 null，releaseOwnedSession 不会访问它。
        root.releaseOwnedSession()
    }

    Connections {
        target: root.manager
        function onChanged(id) {
            if (String(id) === root.instanceId || String(id) === "")
                root.sync()
        }
    }
    Connections {
        target: root.controller
        function onInstancesChanged() { root.sync() }
    }

    // ======== 主视图（安装面板打开时隐藏） ========
    ColumnLayout {
        id: mainColumn
        anchors.fill: parent
        visible: !root.installOpen
        spacing: Kirigami.Units.smallSpacing

        // ---- 标题：版本 + 刷新 + 导出 LQJ ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Kirigami.Heading {
                objectName: "versionPaneHeading"
                Layout.fillWidth: true
                level: 2
                text: qsTrId("version.heading")
                elide: Text.ElideRight
            }
            QQC2.Button {
                objectName: "instanceVersionRefreshButton"
                text: qsTrId("version.refresh")
                icon.name: "view-refresh"
                onClicked: root.refresh()
                QQC2.ToolTip.visible: refreshHover.hovered
                QQC2.ToolTip.text: qsTrId("version.refresh.tooltip")
                HoverHandler { id: refreshHover }
            }
            QQC2.Button {
                objectName: "instanceVersionExportButton"
                text: qsTrId("version.export")
                icon.name: "archive-insert"
                onClicked: root.requestExport()
                QQC2.ToolTip.visible: exportHover.hovered
                QQC2.ToolTip.text: qsTrId("version.export.tooltip")
                HoverHandler { id: exportHover }
            }
        }

        // ---- 主体：左侧列表 + 右侧操作 ----
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Kirigami.Units.smallSpacing

            // ======== 左：可搜索组件列表 ========
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 0
                spacing: Kirigami.Units.smallSpacing

                Rectangle {
                    id: listCard
                    objectName: "versionListCard"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: Kirigami.Units.gridUnit * 4
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.alternateBackgroundColor
                    border.width: 1
                    border.color: Kirigami.Theme.backgroundColor

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: Kirigami.Units.smallSpacing
                        spacing: 2

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            Item { Layout.preferredWidth: Math.round(Kirigami.Units.gridUnit * 1.5) }
                            QQC2.Label {
                                objectName: "versionListNameHeader"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: qsTrId("version.column.name")
                                font.bold: true
                                font.pointSize: Kirigami.Theme.smallFont.pointSize
                                color: Kirigami.Theme.neutralTextColor
                                elide: Text.ElideRight
                            }
                            QQC2.Label {
                                objectName: "versionListVersionHeader"
                                Layout.preferredWidth: root.versionColumnWidth
                                Layout.maximumWidth: root.versionColumnWidth
                                text: qsTrId("version.column.version")
                                font.bold: true
                                font.pointSize: Kirigami.Theme.smallFont.pointSize
                                color: Kirigami.Theme.neutralTextColor
                                elide: Text.ElideRight
                            }
                        }
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 1
                            color: Kirigami.Theme.backgroundColor
                        }
                        ListView {
                            id: componentList
                            objectName: "versionComponentList"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 0
                            clip: true
                            spacing: 2
                            boundsBehavior: Flickable.StopAtBounds
                            model: root.filteredRows
                            QQC2.ScrollBar.vertical: QQC2.ScrollBar { policy: QQC2.ScrollBar.AsNeeded }
                            delegate: Rectangle {
                                id: rowItem
                                required property var modelData
                                readonly property string rowKey: rowItem.modelData.key !== undefined && rowItem.modelData.key !== null ? String(rowItem.modelData.key) : ""
                                readonly property string rowName: {
                                    if (rowItem.modelData.name !== undefined && rowItem.modelData.name !== null && String(rowItem.modelData.name).length > 0)
                                        return String(rowItem.modelData.name)
                                    return rowItem.rowKey.length > 0 ? rowItem.rowKey : qsTrId("version.row.fallbackKey")
                                }
                                readonly property string rowVersion: rowItem.modelData.version !== undefined && rowItem.modelData.version !== null ? String(rowItem.modelData.version) : ""
                                readonly property string rowDetail: rowItem.modelData.detail !== undefined && rowItem.modelData.detail !== null ? String(rowItem.modelData.detail) : ""
                                readonly property string rowStatus: rowItem.rowDetail.length > 0 ? rowItem.rowDetail : (rowItem.modelData.enabled === true ? qsTrId("version.state.enabled") : qsTrId("version.state.disabled"))
                                readonly property bool rowEnabled: rowItem.modelData.enabled === true
                                readonly property bool rowCanToggle: rowItem.modelData.canToggle === true
                                readonly property bool rowSelected: root.selectedKey === rowItem.rowKey
                                readonly property bool rowHovered: rowHover.hovered
                                readonly property bool rowIsLwjgl: rowItem.rowKey === "lwjgl"
                                readonly property bool showLwjglCombo: rowItem.rowIsLwjgl && rowItem.rowCanChange
                                readonly property bool rowCanChange: rowItem.modelData.canChange !== false
                                width: Math.max(0, componentList.width - Kirigami.Units.gridUnit * 1.2)
                                height: Math.max(Math.round(Kirigami.Units.gridUnit * 2.3), rowContent.implicitHeight + Kirigami.Units.smallSpacing)
                                radius: Kirigami.Units.cornerRadius
                                color: rowItem.rowSelected ? Kirigami.Theme.highlightColor
                                       : (rowItem.rowHovered ? Kirigami.Theme.backgroundColor : "transparent")
                                objectName: "versionRow-" + rowItem.rowKey
                                Accessible.role: Accessible.ListItem
                                Accessible.name: rowItem.rowSelected
                                                 ? Format.formatArgs(qsTrId("version.row.a11ySelected"), [rowItem.rowName, rowItem.rowVersion, rowItem.rowStatus])
                                                 : Format.formatArgs(qsTrId("version.row.a11y"), [rowItem.rowName, rowItem.rowVersion, rowItem.rowStatus])
                                Accessible.selected: rowItem.rowSelected
                                Accessible.onPressAction: root.selectRow(rowItem.rowKey)

                                RowLayout {
                                    id: rowContent
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    anchors.leftMargin: Kirigami.Units.smallSpacing
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    QQC2.CheckBox {
                                        objectName: "versionRowToggle-" + rowItem.rowKey
                                        checked: rowItem.rowEnabled
                                        checkable: false
                                        enabled: rowItem.rowCanToggle && !root.managerBusy && !root.launchBlocked
                                        padding: 0
                                        spacing: 0
                                        implicitWidth: Math.round(Kirigami.Units.gridUnit * 1.5)
                                        implicitHeight: Math.round(Kirigami.Units.gridUnit * 1.5)
                                        Accessible.name: (rowItem.rowEnabled ? qsTrId("version.row.toggleA11y.disable") : qsTrId("version.row.toggleA11y.enable")).arg(rowItem.rowName)
                                        QQC2.ToolTip.visible: toggleHover.hovered && (!rowItem.rowCanToggle || root.managerBusy || root.launchBlocked)
                                        QQC2.ToolTip.text: !rowItem.rowCanToggle ? qsTrId("version.row.toggleUnavailable")
                                                          : (root.launchBlocked ? root.launchBlockedReason : qsTrId("version.error.busy"))
                                        HoverHandler { id: toggleHover }
                                        onClicked: root.toggleRow(rowItem.rowKey)
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: 0
                                        QQC2.Label {
                                            objectName: "versionRowName-" + rowItem.rowKey
                                            Layout.fillWidth: true
                                            text: rowItem.rowName
                                            elide: Text.ElideRight
                                            font.bold: rowItem.rowSelected
                                            color: rowItem.rowSelected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                        }
                                        QQC2.Label {
                                            objectName: "versionRowStatus-" + rowItem.rowKey
                                            Layout.fillWidth: true
                                            text: rowItem.rowStatus
                                            elide: Text.ElideRight
                                            font: Kirigami.Theme.smallFont
                                            color: root.rowStatusColor(rowItem.modelData, rowItem.rowSelected)
                                            QQC2.ToolTip.visible: statusHover.hovered && truncated
                                            QQC2.ToolTip.text: rowItem.rowStatus
                                            HoverHandler { id: statusHover }
                                        }
                                    }
                                    QQC2.Label {
                                        objectName: "versionRowVersion-" + rowItem.rowKey
                                        visible: !rowItem.showLwjglCombo
                                        Layout.preferredWidth: root.versionColumnWidth
                                        Layout.maximumWidth: root.versionColumnWidth
                                        Layout.minimumWidth: 0
                                        text: rowItem.rowVersion
                                        elide: Text.ElideRight
                                        color: rowItem.rowSelected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                        QQC2.ToolTip.visible: versionTextHover.hovered && truncated
                                        QQC2.ToolTip.text: rowItem.rowVersion
                                        HoverHandler { id: versionTextHover }
                                    }
                                    QQC2.ComboBox {
                                        id: lwjglCombo
                                        // 仅 LWJGL 行的下拉使用可预期名；其他行不实例化可见控件也不与其重名。
                                        objectName: rowItem.rowIsLwjgl ? "versionLwjglCombo" : "versionLwjglComboHidden-" + rowItem.rowKey
                                        visible: rowItem.showLwjglCombo
                                        Layout.preferredWidth: root.versionColumnWidth
                                        Layout.maximumWidth: root.versionColumnWidth
                                        Layout.minimumWidth: 0
                                        model: root.lwjglOptions
                                        textRole: "label"
                                        currentIndex: root.lwjglIndex(rowItem.modelData)
                                        enabled: !root.managerBusy && rowItem.rowCanChange && !root.launchBlocked
                                        onActivated: root.chooseLwjgl(root.lwjglOptions[currentIndex].value)
                                        QQC2.ToolTip.visible: lwjglHover.hovered
                                        QQC2.ToolTip.text: root.launchBlocked ? root.launchBlockedReason : qsTrId("version.lwjgl.tooltip")
                                        HoverHandler { id: lwjglHover }
                                    }
                                }
                                HoverHandler { id: rowHover; cursorShape: Qt.PointingHandCursor }
                                TapHandler { onTapped: root.selectRow(rowItem.rowKey) }
                            }
                        }
                    }

                    // 空态 / 无 manager 说明：覆盖层居中显示，不参与列表布局。
                    Item {
                        anchors.fill: parent
                        z: 2
                        visible: componentList.count === 0
                        QQC2.Label {
                            objectName: "versionListEmptyLabel"
                            anchors.centerIn: parent
                            width: Math.min(listCard.width - Kirigami.Units.gridUnit * 2, Kirigami.Units.gridUnit * 18)
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            font: Kirigami.Theme.smallFont
                            color: Kirigami.Theme.neutralTextColor
                            text: {
                                if (!root.hasManager) return qsTrId("version.error.managerUnavailable")
                                if (!root.hasInfo) return qsTrId("version.list.loading")
                                if (root.rows.length === 0) return qsTrId("version.list.empty")
                                return qsTrId("version.list.emptySearch").arg(root.searchText)
                            }
                        }
                    }
                }

                // 左下搜索。
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: componentSearchField
                        objectName: "versionSearchField"
                        Layout.fillWidth: true
                        placeholderText: qsTrId("version.search.placeholder")
                        text: root.searchText
                        selectByMouse: true
                        onTextChanged: {
                            if (text !== root.searchText)
                                root.searchText = text
                        }
                        Keys.onEscapePressed: {
                            text = ""
                            root.searchText = ""
                        }
                    }
                    QQC2.Label {
                        objectName: "versionSearchCountLabel"
                        visible: root.searchText.length > 0 && root.rows.length > 0
                        text: root.filteredRows.length + "/" + root.rows.length
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                    }
                }
            }

            // ======== 右：竖排操作（分组留白分隔，紧凑窄窗可滚动） ========
            ColumnLayout {
                objectName: "versionActionsColumn"
                // 固定右侧操作列宽：紧凑窗（740×580）下不挤压列表，也不被提示文字撑宽。
                Layout.preferredWidth: Math.round(Kirigami.Units.gridUnit * 11.5)
                Layout.minimumWidth: Math.round(Kirigami.Units.gridUnit * 9)
                Layout.maximumWidth: Math.round(Kirigami.Units.gridUnit * 11.5)
                Layout.fillHeight: true
                spacing: Kirigami.Units.smallSpacing

                QQC2.ScrollView {
                    id: actionsScroll
                    objectName: "versionActionsScroll"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    contentWidth: availableWidth
                    contentHeight: actionsColumn.implicitHeight
                    QQC2.ScrollBar.vertical.policy: QQC2.ScrollBar.AsNeeded

                    ColumnLayout {
                        id: actionsColumn
                        width: actionsScroll.availableWidth
                        spacing: Kirigami.Units.smallSpacing

                        // 组 1：版本与组件编辑
                        QQC2.Button {
                            objectName: "versionChangeButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.change")
                            icon.name: "system-software-install"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canOpenInstall
                            onClicked: root.beginInstall("change")
                            QQC2.ToolTip.visible: changeHover.hovered
                            QQC2.ToolTip.text: root.installDisabledReason.length > 0 ? root.installDisabledReason : qsTrId("version.action.change.tooltip")
                            HoverHandler { id: changeHover }
                        }
                        QQC2.Button {
                            objectName: "versionMoveUpButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.moveUp")
                            icon.name: "go-up"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canMoveUp
                            onClicked: root.moveUp()
                            QQC2.ToolTip.visible: upHover.hovered
                            QQC2.ToolTip.text: root.moveUpReason.length > 0 ? root.moveUpReason : qsTrId("version.action.moveUp.tooltip")
                            HoverHandler { id: upHover }
                        }
                        QQC2.Button {
                            objectName: "versionMoveDownButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.moveDown")
                            icon.name: "go-down"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canMoveDown
                            onClicked: root.moveDown()
                            QQC2.ToolTip.visible: downHover.hovered
                            QQC2.ToolTip.text: root.moveDownReason.length > 0 ? root.moveDownReason : qsTrId("version.action.moveDown.tooltip")
                            HoverHandler { id: downHover }
                        }
                        QQC2.Button {
                            objectName: "versionDeleteButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.delete")
                            icon.name: "edit-delete"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canDelete
                            onClicked: root.deleteSelected()
                            QQC2.ToolTip.visible: deleteHover.hovered
                            QQC2.ToolTip.text: root.deleteReason.length > 0 ? root.deleteReason : qsTrId("version.action.delete.tooltip")
                            HoverHandler { id: deleteHover }
                        }
                        QQC2.Button {
                            objectName: "versionRollbackButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.rollback")
                            icon.name: "edit-undo"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canRollback
                            onClicked: root.rollback()
                            QQC2.ToolTip.visible: rollbackHover.hovered
                            QQC2.ToolTip.text: root.rollbackReason.length > 0 ? root.rollbackReason : qsTrId("version.action.rollback.tooltip")
                            HoverHandler { id: rollbackHover }
                        }

                        // 组 2：加载器与 OptiFine
                        Item { Layout.fillWidth: true; Layout.preferredHeight: Kirigami.Units.smallSpacing }
                        QQC2.Button {
                            objectName: "versionInstallLoaderButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.installLoader")
                            icon.name: "application-x-addon"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canOpenInstall
                            onClicked: root.beginInstall("loader")
                            QQC2.ToolTip.visible: loaderHover.hovered
                            QQC2.ToolTip.text: root.installDisabledReason.length > 0 ? root.installDisabledReason : qsTrId("version.action.installLoader.tooltip")
                            HoverHandler { id: loaderHover }
                        }
                        QQC2.Button {
                            objectName: "versionManageOptiFineButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.manageOptiFine")
                            icon.name: "video-display"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canOpenInstall
                            onClicked: root.beginInstall("optifine")
                            QQC2.ToolTip.visible: optifineHover.hovered
                            QQC2.ToolTip.text: root.installDisabledReason.length > 0 ? root.installDisabledReason : qsTrId("version.action.manageOptiFine.tooltip")
                            HoverHandler { id: optifineHover }
                        }

                        // 组 3：Minecraft.jar
                        Item { Layout.fillWidth: true; Layout.preferredHeight: Kirigami.Units.smallSpacing }
                        QQC2.Button {
                            objectName: "versionAddToJarButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.addPatch")
                            icon.name: "list-add"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canPatch
                            onClicked: patchFileDialog.open()
                            QQC2.ToolTip.visible: patchHover.hovered
                            QQC2.ToolTip.text: root.patchReason.length > 0 ? root.patchReason : qsTrId("version.action.addPatch.tooltip")
                            HoverHandler { id: patchHover }
                        }
                        QQC2.Button {
                            objectName: "versionReplaceJarButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.replaceJar")
                            icon.name: "document-import"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canReplace
                            onClicked: replaceFileDialog.open()
                            QQC2.ToolTip.visible: replaceHover.hovered
                            QQC2.ToolTip.text: root.replaceReason.length > 0 ? root.replaceReason : qsTrId("version.action.replaceJar.tooltip")
                            HoverHandler { id: replaceHover }
                        }

                        // 组 4：目录与维护
                        Item { Layout.fillWidth: true; Layout.preferredHeight: Kirigami.Units.smallSpacing }
                        QQC2.Button {
                            objectName: "versionOpenGameButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.openGame")
                            icon.name: "folder-open"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canOpenGame
                            onClicked: root.openGameFolder()
                            QQC2.ToolTip.visible: openGameHover.hovered
                            QQC2.ToolTip.text: root.openGameReason.length > 0 ? root.openGameReason : qsTrId("version.action.openGame.tooltip")
                            HoverHandler { id: openGameHover }
                        }
                        QQC2.Button {
                            objectName: "versionOpenLibrariesButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.openLibraries")
                            icon.name: "folder"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canOpenLibraries
                            onClicked: root.openLibrariesFolder()
                            QQC2.ToolTip.visible: openLibHover.hovered
                            QQC2.ToolTip.text: root.openLibrariesReason.length > 0 ? root.openLibrariesReason : qsTrId("version.action.openLibraries.tooltip")
                            HoverHandler { id: openLibHover }
                        }
                        QQC2.Button {
                            objectName: "versionReloadButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.reload")
                            icon.name: "view-refresh"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canReload
                            onClicked: root.reloadComponents()
                            QQC2.ToolTip.visible: reloadHover.hovered
                            QQC2.ToolTip.text: root.reloadReason.length > 0 ? root.reloadReason : qsTrId("version.action.reload.tooltip")
                            HoverHandler { id: reloadHover }
                        }
                        QQC2.Button {
                            objectName: "versionDownloadAllButton"
                            Layout.fillWidth: true
                            text: qsTrId("version.action.repair")
                            icon.name: "download"
                            icon.width: Kirigami.Units.iconSizes.small
                            icon.height: Kirigami.Units.iconSizes.small
                            enabled: root.canRepair
                            onClicked: root.repairAll()
                            QQC2.ToolTip.visible: repairHover.hovered
                            QQC2.ToolTip.text: root.repairReason.length > 0 ? root.repairReason : qsTrId("version.action.repair.tooltip")
                            HoverHandler { id: repairHover }
                        }
                    }
                }

                // 局部操作禁用提示：选中行 / 禁用原因常驻可见（悬停按钮也有同样的提示）。
                QQC2.Label {
                    objectName: "versionActionHintLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    Layout.preferredWidth: 0
                    font: Kirigami.Theme.smallFont
                    color: (root.baseDisabledReason.length > 0 || root.launchBlocked) ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                    text: root.actionHint
                }
            }
        }

        // ---- 行操作冲突：先说明原因，再提供有依据的「换成兼容版本」；确认只调整安装选择/会话，
        // 仍需在安装面板显式点击「安装并应用」；无法证明兼容则禁止并保留现状。 ----
        Rectangle {
            objectName: "versionConflictBox"
            Layout.fillWidth: true
            visible: root.conflictVisible
            radius: Kirigami.Units.cornerRadius
            color: Kirigami.Theme.negativeBackgroundColor
            border.width: 1
            border.color: Kirigami.Theme.negativeTextColor
            implicitHeight: conflictColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
            ColumnLayout {
                id: conflictColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: Kirigami.Units.smallSpacing
                spacing: Kirigami.Units.smallSpacing
                QQC2.Label {
                    objectName: "versionConflictReasonLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.negativeTextColor
                    text: root.conflictReasonText.length > 0 ? root.conflictReasonText : root.displayError
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: !root.paneAlternativesOpen
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "versionPaneAlternativesButton"
                        text: qsTrId("version.conflict.changeToCompatible")
                        icon.name: "dialog-ok-apply"
                        enabled: !root.managerBusy && !root.launchBlocked
                        onClicked: root.refreshPaneAlternatives()
                        QQC2.ToolTip.visible: paneAltHover.hovered
                        QQC2.ToolTip.text: root.launchBlocked ? root.launchBlockedReason : qsTrId("version.conflict.changeToCompatible.tooltip")
                        HoverHandler { id: paneAltHover }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.negativeTextColor
                        text: qsTrId("version.conflict.retainedHint")
                    }
                }
                ColumnLayout {
                    objectName: "versionPaneAlternativesBox"
                    Layout.fillWidth: true
                    visible: root.paneAlternativesOpen && root.alternatives.length > 0
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font.bold: true
                        color: Kirigami.Theme.textColor
                        text: qsTrId("version.conflict.alternativesTitle")
                    }
                    Repeater {
                        model: root.alternatives
                        delegate: Rectangle {
                            id: paneAltRow
                            required property var modelData
                            required property int index
                            readonly property bool picked: root.paneSelectedAlt === paneAltRow.index
                            Layout.fillWidth: true
                            objectName: "versionPaneAlternativeRow-" + paneAltRow.index
                            radius: Kirigami.Units.cornerRadius
                            color: paneAltRow.picked ? Kirigami.Theme.alternateBackgroundColor : "transparent"
                            border.width: 1
                            border.color: paneAltRow.picked ? Kirigami.Theme.highlightColor : "transparent"
                            implicitHeight: paneAltContent.implicitHeight + Kirigami.Units.smallSpacing
                            RowLayout {
                                id: paneAltContent
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.margins: Kirigami.Units.smallSpacing
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.RadioButton {
                                    objectName: "versionPaneAlternativeRadio-" + paneAltRow.index
                                    checked: paneAltRow.picked
                                    enabled: !root.managerBusy && !root.launchBlocked
                                    onClicked: root.paneSelectedAlt = paneAltRow.index
                                    Accessible.name: String(paneAltRow.modelData.title || "")
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 0
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: String(paneAltRow.modelData.title || "")
                                        wrapMode: Text.WrapAnywhere
                                        color: Kirigami.Theme.textColor
                                        font.bold: paneAltRow.picked
                                    }
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: String(paneAltRow.modelData.description || "")
                                        visible: text.length > 0
                                        wrapMode: Text.WrapAnywhere
                                        font: Kirigami.Theme.smallFont
                                        color: Kirigami.Theme.neutralTextColor
                                    }
                                }
                            }
                            TapHandler { enabled: !root.managerBusy && !root.launchBlocked; onTapped: root.paneSelectedAlt = paneAltRow.index }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        Item { Layout.fillWidth: true }
                        QQC2.Button {
                            objectName: "versionPaneAlternativeCancelButton"
                            text: qsTrId("version.alternatives.cancel")
                            enabled: !root.managerBusy
                            onClicked: root.cancelPaneAlternatives()
                        }
                        QQC2.Button {
                            objectName: "versionPaneAlternativeConfirmButton"
                            text: qsTrId("version.alternatives.confirm")
                            icon.name: "dialog-ok-apply"
                            highlighted: true
                            enabled: !root.managerBusy && !root.launchBlocked && root.alternatives.length > 0
                            onClicked: root.confirmPaneAlternative()
                        }
                    }
                }
            }
        }

        // ---- 版本详情（保留原字段与 objectName；目录旁保留原打开目录按钮） ----
        Rectangle {
            id: detailsCard
            objectName: "versionDetailsCard"
            visible: !root.paneAlternativesOpen
            Layout.fillWidth: true
            radius: Kirigami.Units.cornerRadius
            color: Kirigami.Theme.alternateBackgroundColor
            border.width: 1
            border.color: Kirigami.Theme.backgroundColor
            implicitHeight: detailsColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
            ColumnLayout {
                id: detailsColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.margins: Kirigami.Units.smallSpacing
                spacing: 2
                readonly property real labelWidth: Math.round(Kirigami.Units.gridUnit * 4.2)

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label { Layout.preferredWidth: detailsColumn.labelWidth; text: qsTrId("version.details.name"); color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight }
                    QQC2.Label {
                        objectName: "versionNameValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.name.length > 0 ? root.name : "—"
                        elide: Text.ElideRight
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label { Layout.preferredWidth: detailsColumn.labelWidth; text: qsTrId("version.details.gameVersion"); color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight }
                    QQC2.Label {
                        objectName: "versionGameValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.gameVersion.length > 0 ? root.gameVersion : "—"
                        elide: Text.ElideRight
                        color: Kirigami.Theme.textColor
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label { Layout.preferredWidth: detailsColumn.labelWidth; text: qsTrId("version.details.loader"); color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight }
                    QQC2.Label {
                        objectName: "versionLoaderValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.loaderText.length > 0 ? root.loaderText : qsTrId("version.loader.vanilla")
                        elide: Text.ElideRight
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label { Layout.preferredWidth: detailsColumn.labelWidth; text: qsTrId("version.details.java"); color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight }
                    QQC2.Label {
                        objectName: "versionJavaValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.javaText.length > 0 ? root.javaText : qsTrId("version.details.javaFallback")
                        elide: Text.ElideRight
                        color: Kirigami.Theme.textColor
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label { Layout.preferredWidth: detailsColumn.labelWidth; text: qsTrId("version.details.versionDirectory"); color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight }
                    QQC2.Label {
                        objectName: "versionDirectoryValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.versionDirectory.length > 0 ? root.versionDirectory : "—"
                        elide: Text.ElideMiddle
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.textColor
                        QQC2.ToolTip.visible: versionDirHover.hovered && truncated
                        QQC2.ToolTip.text: root.versionDirectory
                        HoverHandler { id: versionDirHover }
                    }
                    QQC2.ToolButton {
                        objectName: "instanceOpenVersionDirButton"
                        icon.name: "folder-open"
                        implicitWidth: Kirigami.Units.gridUnit * 1.5
                        implicitHeight: Kirigami.Units.gridUnit * 1.5
                        padding: 0
                        enabled: root.versionDirectory.length > 0
                        onClicked: root.openVersionDirectory()
                        QQC2.ToolTip.visible: openVersionDirHover.hovered
                        QQC2.ToolTip.text: root.versionDirectory.length > 0 ? qsTrId("version.openVersionDir.tooltip") : qsTrId("version.openVersionDir.unavailable")
                        HoverHandler { id: openVersionDirHover }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label { Layout.preferredWidth: detailsColumn.labelWidth; text: qsTrId("version.details.instanceDirectory"); color: Kirigami.Theme.neutralTextColor; elide: Text.ElideRight }
                    QQC2.Label {
                        objectName: "versionInstanceDirectoryValue"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: root.directory.length > 0 ? root.directory : "—"
                        elide: Text.ElideMiddle
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.textColor
                        QQC2.ToolTip.visible: instanceDirHover.hovered && truncated
                        QQC2.ToolTip.text: root.directory
                        HoverHandler { id: instanceDirHover }
                    }
                    QQC2.ToolButton {
                        objectName: "instanceOpenInstanceDirButton"
                        icon.name: "folder-open"
                        implicitWidth: Kirigami.Units.gridUnit * 1.5
                        implicitHeight: Kirigami.Units.gridUnit * 1.5
                        padding: 0
                        enabled: root.directory.length > 0
                        onClicked: root.openInstanceDirectory()
                        QQC2.ToolTip.visible: openInstanceDirHover.hovered
                        QQC2.ToolTip.text: root.directory.length > 0 ? qsTrId("version.openInstanceDir.tooltip") : qsTrId("version.openInstanceDir.unavailable")
                        HoverHandler { id: openInstanceDirHover }
                    }
                }
            }
        }

        // ---- 状态/错误（局部操作失败、冲突原因、控制器状态） ----
        QQC2.Label {
            objectName: "versionStatusLabel"
            Layout.fillWidth: true
            visible: root.conflictVisible ? root.conflictStatusText.length > 0 : (root.displayError.length > 0 || root.displayStatus.length > 0)
            wrapMode: Text.WrapAnywhere
            font: Kirigami.Theme.smallFont
            color: (root.displayError.length > 0 && !root.conflictVisible && !root.conflictRetained) ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            text: root.conflictVisible ? root.conflictStatusText
                  : (root.conflictRetained ? root.managerStatus
                     : (root.displayError.length > 0 ? root.displayError : root.displayStatus))
        }
    }

    // ---- 安装/更改面板：仅在 beginInstall 成功后按需加载，退出释放（endInstall） ----
    Loader {
        id: installLoader
        anchors.fill: parent
        active: root.installOpen
        source: root.installOpen ? "VersionInstallPanel.qml" : ""
        visible: root.installOpen
        onLoaded: root.configureInstallPanel(item)
    }

    // 选择本地补丁 / 替换 JAR：value 传本地 file URL，不改写共享原版 JAR。
    FileDialog {
        id: patchFileDialog
        objectName: "versionPatchFileDialog"
        title: qsTrId("version.fileDialog.patch.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("version.fileDialog.filter.jarZip"), qsTrId("version.fileDialog.filter.all")]
        onAccepted: root.applyLocalFile("patch", String(selectedFile))
    }
    FileDialog {
        id: replaceFileDialog
        objectName: "versionReplaceFileDialog"
        title: qsTrId("version.fileDialog.replace.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("version.fileDialog.filter.jar"), qsTrId("version.fileDialog.filter.all")]
        onAccepted: root.applyLocalFile("replace", String(selectedFile))
    }
}