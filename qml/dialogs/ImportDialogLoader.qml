import QtQuick
import QtQuick.Controls as QQC2

// 页面保留轻量入口，真正打开时才装载导入预览和文件选择控件。
Loader {
    id: loader
    objectName: "importDialogLoader"
    required property var instancesController
    readonly property var importController: typeof importer !== "undefined" ? importer : null
    readonly property QQC2.Dialog popup: item as QQC2.Dialog
    active: false
    source: Qt.resolvedUrl("ImportDialog.qml")

    function open() {
        if (importController && !importController.importing) {
            importController.reset()
            if (instancesController) {
                const path = instancesController.currentInstanceVersionDirectory || instancesController.gamePath
                if (path) importController.sourcePath = path
            }
        }
        if (popup) popup.open()
        else active = true
    }
    onLoaded: (item as QQC2.Dialog).open()

    function releaseClosed() {
        if (!popup || popup.visible) return
        active = false
        // 预览可能列出大量资源文件。已完成的实例保存在实例控制器中。
        if (importController && !importController.importing) importController.reset()
    }
    Connections {
        target: loader.popup
        function onClosed() { Qt.callLater(loader.releaseClosed) }
    }
}
