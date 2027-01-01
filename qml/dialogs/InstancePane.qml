// 游戏实例管理窗口各分区的公共基类：固定实例 ID、上下文属性守卫与只读小工具。
// 分区本身不保存业务状态：所有数据经 instanceFiles 从实例目录实时读取，经 instances 保存设置。
import QtQuick
import org.kde.kirigami as Kirigami

Item {
    id: pane

    // 由 InstanceWindow 在创建分区时绑定；窗口只服务这一个实例，不跟随主窗口的当前选中项。
    property string instanceId: ""
    // 分区标识（用于 objectName 与日志分组等）。
    property string paneKey: ""

    readonly property var controller: (typeof instances !== "undefined" ? instances : null)
    readonly property var files: (typeof instanceFiles !== "undefined" ? instanceFiles : null)

    // 当前界面语言修订（localeRevision）：让读取文件服务文案的绑定在热切换后重算，
    // 不依赖业务信号，也不触发文件 I/O。独立于 InstanceVersionPane 的 i18nLanguage
    // （版本分区另有 ComponentManager 消息空间）。
    readonly property string localeRevision: (typeof i18n !== "undefined" && i18n !== null) ? String(i18n.language || "") : ""
    // 兼容既有分区对语言修订的旧名；与 localeRevision 等价。
    readonly property string paneLanguage: pane.localeRevision
    // 文件服务最近一次失败的消息快照 {token, text}；token 只属于 instanceFiles.messageText。
    // 不放进版本分区的 errorSnapshot：那里保存的是 ComponentManager 的 token 空间。
    property var fileErrorSnapshot: null

    // 本实例正在运行（不是别的实例）。旧控制器没有 runningInstanceId 时退回当前实例判断。
    readonly property bool gameRunning: {
        if (!pane.controller)
            return false
        var runningId = pane.controller.runningInstanceId
        if (typeof runningId === "string" && runningId.length > 0)
            return runningId === pane.instanceId
        if (pane.controller.running === true && typeof pane.controller.currentInstanceId === "string")
            return pane.controller.currentInstanceId === pane.instanceId
        return false
    }

    function formatSize(bytes) {
        var value = Number(bytes || 0)
        if (value < 1024) return value + " B"
        if (value < 1024 * 1024) return (value / 1024).toFixed(1) + " KB"
        if (value < 1024 * 1024 * 1024) return (value / (1024 * 1024)).toFixed(1) + " MB"
        return (value / (1024 * 1024 * 1024)).toFixed(2) + " GB"
    }

    function formatTime(ms) {
        if (!ms || Number(ms) <= 0) return ""
        return Qt.formatDateTime(new Date(Number(ms)), "yyyy-MM-dd HH:mm")
    }

    // 操作失败时取文件服务的 lastError；成功返回空串。
    function fileError() {
        if (pane.files && pane.files.lastError) return String(pane.files.lastError)
        return qsTrId("files.common.fileError")
    }

    // 文件服务的原始错误说明（无原始说明时返回空串，由调用方选择本地化兜底文案）。
    function fileErrorRaw() {
        if (pane.files && pane.files.lastError) return String(pane.files.lastError)
        return ""
    }

    // 捕获文件服务当前错误的稳定快照；必须在 refresh/下一次文件操作清除 InstanceFiles.error 之前调用。
    function captureFileErrorSnapshot() {
        if (!pane.files || !pane.files.errorMessage) return null
        var value = pane.files.errorMessage
        if (!value || typeof value !== "object" || value.token === undefined || value.token === null) return null
        return { token: value.token, text: value.text !== undefined && value.text !== null ? String(value.text) : "" }
    }

    // 按当前语言渲染文件服务错误的稳定快照；token 有效时经 pane.files.messageText(token) 惰性查表，
    // token 失效时退回捕获时的文本（不再查表/格式化，也不交给 controller/manager）。
    function renderFileErrorSnapshot(snapshot) {
        var lang = pane.localeRevision
        if (!snapshot || typeof snapshot !== "object") return ""
        if (snapshot.token !== undefined && snapshot.token !== null && pane.files
                && typeof pane.files.messageText === "function") {
            var tokenText = pane.files.messageText(snapshot.token)
            if (tokenText !== undefined && tokenText !== null && String(tokenText).length > 0)
                return String(tokenText)
        }
        if (snapshot.raw !== undefined && snapshot.raw !== null) return String(snapshot.raw)
        return String(snapshot.text !== undefined && snapshot.text !== null ? snapshot.text : "")
    }

    // 把文件服务失败写入分区的 error 文案，并保存稳定快照。
    // 有 {token, text} 快照时（调用方在 refresh 清除错误前捕获，或直接取 readLog/servers map 内的
    // errorMessage），用惰性闭包在真正展示/语言切换时才调用 pane.files.messageText(token)；
    // token 失效时退回捕获文本/当前 QString，绝不查表或再次 .arg；无快照时保持原 QString 兜底。
    // 不把文件服务的 token 交给分区的 errorSnapshot：版本分区继承本基类，但那里是
    // ComponentManager 的 token 空间；闭包只调用 pane.files.messageText，绝不碰 controller/manager。
    function setFileError(raw, snapshot) {
        var detail = raw ? String(raw) : fileErrorRaw()
        var tokenMap = null
        if (snapshot && typeof snapshot === "object" && snapshot.token !== undefined && snapshot.token !== null)
            tokenMap = snapshot
        else
            tokenMap = pane.captureFileErrorSnapshot()
        if (tokenMap) {
            var captured = {
                token: tokenMap.token,
                text: (tokenMap.text !== undefined && tokenMap.text !== null) ? String(tokenMap.text) : detail
            }
            var fallback = captured.text.length > 0 ? captured.text : detail
            // 先经分区 setError 注册惰性闭包（会清掉旧快照字段），再写回文件服务快照。
            pane.setError(function() {
                var text = pane.renderFileErrorSnapshot(captured)
                if (text.length > 0) return text
                return fallback.length > 0 ? fallback : qsTrId("files.common.fileError")
            }, "")
            pane.fileErrorSnapshot = captured
            return
        }
        pane.setError(detail.length > 0 ? null : function() { return qsTrId("files.common.fileError") }, detail)
        pane.fileErrorSnapshot = null
    }

    // 操作失败时取实例控制器可能给出的说明。
    function controllerError(fallback) {
        if (pane.controller && pane.controller.actionError) return String(pane.controller.actionError)
        return fallback
    }
}