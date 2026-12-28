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
        return "文件操作失败"
    }

    // 操作失败时取实例控制器可能给出的说明。
    function controllerError(fallback) {
        if (pane.controller && pane.controller.actionError) return String(pane.controller.actionError)
        return fallback
    }
}
