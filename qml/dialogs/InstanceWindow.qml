// 游戏实例的独立管理窗口：按创建时固定的实例 ID 打开（required property instanceId），
// 不依赖主窗口的当前选中项；同一 ID 由主窗口保证只开一个，关闭后由主窗口经 closing 清理。
// 左侧按顺序：Minecraft 日志、版本、Mod、资源包、光影包、备注、世界、服务器、截图、设置、其他日志；
// 底部：启动游戏、结束进程（二次确认）、关闭。所有读写都经 instances / instanceFiles，
// 分区只读本地实例目录，不上传；运行中禁止会与游戏冲突的文件修改。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

QQC2.ApplicationWindow {
    id: root
    objectName: "instanceWindow"
    required property string instanceId
    title: (root.detailName.length > 0 ? root.detailName : "游戏实例") + " - 实例管理"
    width: 1060
    height: 740
    minimumWidth: 740
    minimumHeight: 580
    visible: false
    color: Kirigami.Theme.backgroundColor

    // 上下文属性（main.cpp 注入）：instances / instanceFiles / settings；全部 typeof 守卫。
    readonly property var controller: (typeof instances !== "undefined" ? instances : null)
    readonly property var files: (typeof instanceFiles !== "undefined" ? instanceFiles : null)
    readonly property var settingsController: (typeof settings !== "undefined" ? settings : null)

    // ---- 固定实例的详情（instanceDetails 快照；instancesChanged 时刷新） ----
    property var details: ({})
    property bool instanceExists: false
    readonly property string detailName: root.instanceExists && root.details && root.details.name ? String(root.details.name) : ""
    readonly property string groupName: root.instanceExists && root.details && root.details.group ? String(root.details.group) : ""
    readonly property string iconName: root.instanceExists && root.details && root.details.icon ? String(root.details.icon) : ""
    readonly property bool iconIsImage: root.iconName.indexOf("/") === 0 || root.iconName.indexOf("file:") === 0
    readonly property string gameVersion: root.instanceExists && root.details && root.details.gameVersion ? String(root.details.gameVersion) : ""
    readonly property string loaderText: root.instanceExists && root.details && root.details.loaderText ? String(root.details.loaderText) : ""

    // ---- 运行状态（以 runningInstanceId 判断是否本实例在运行，不把别的实例当成自己） ----
    readonly property bool running: {
        if (!root.controller)
            return false
        var runningId = root.controller.runningInstanceId
        if (typeof runningId === "string" && runningId.length > 0)
            return runningId === root.instanceId
        if (root.controller.running === true && typeof root.controller.currentInstanceId === "string")
            return root.controller.currentInstanceId === root.instanceId
        return false
    }
    readonly property string otherRunningId: {
        if (!root.controller)
            return ""
        var runningId = root.controller.runningInstanceId
        if (typeof runningId === "string" && runningId.length > 0 && runningId !== root.instanceId)
            return runningId
        if (root.controller.running === true && typeof root.controller.currentInstanceId === "string"
                && root.controller.currentInstanceId.length > 0 && root.controller.currentInstanceId !== root.instanceId)
            return root.controller.currentInstanceId
        return ""
    }
    readonly property bool preparing: root.controller ? String(root.controller.launchState || "") === "preparing" : false
    readonly property string runningBadgeText: root.running ? "运行中" : (root.preparing ? "正在启动" : "未运行")

    // ---- 分区与窗口状态 ----
    property string currentSection: "logs"
    property bool launchedHere: false
    property bool showFailure: false
    property string failureText: ""
    property string suggestionText: ""
    property string logExcerpt: ""
    property string errorMessage: ""
    property var exportWindow: null
    property var exportComponent: null

    readonly property var sections: [
        { key: "logs", label: "Minecraft 日志", icon: "text-x-generic" },
        { key: "version", label: "版本", icon: "package-x-generic" },
        { key: "mods", label: "Mod", icon: "application-x-addon" },
        { key: "resourcepacks", label: "资源包", icon: "folder-pictures" },
        { key: "shaderpacks", label: "光影包", icon: "video-display" },
        { key: "notes", label: "备注", icon: "accessories-text-editor" },
        { key: "worlds", label: "世界", icon: "folder" },
        { key: "servers", label: "服务器", icon: "network-server" },
        { key: "screenshots", label: "截图", icon: "camera-photo" },
        { key: "settings", label: "设置", icon: "preferences-system" },
        { key: "otherLogs", label: "其他日志", icon: "text-x-generic" }
    ]

    readonly property string statusText: {
        if (root.errorMessage.length > 0)
            return root.errorMessage
        if (root.running)
            return "游戏运行中：结束进程会立即终止游戏，未保存的世界进度可能丢失。"
        if (root.preparing) {
            var phase = root.controller && root.controller.launchPhaseText ? String(root.controller.launchPhaseText) : ""
            return phase.length > 0 ? ("正在启动：" + phase) : "正在启动…"
        }
        if (root.otherRunningId.length > 0)
            return "另一个实例正在运行；请先结束它，再启动本实例。"
        if (!root.instanceExists)
            return "实例已不存在或已被删除。"
        return "就绪：可以启动游戏。"
    }

    function refreshDetails() {
        if (!root.controller || typeof root.controller.instanceDetails !== "function" || root.instanceId.length === 0) {
            root.details = ({})
            root.instanceExists = false
            return
        }
        var data = root.controller.instanceDetails(root.instanceId)
        if (!data || data.id === undefined || data.id === null || String(data.id).length === 0) {
            root.details = ({})
            root.instanceExists = false
            return
        }
        root.details = data
        root.instanceExists = true
    }

    function selectSection(key) {
        if (root.currentSection === key)
            return
        // logs/otherLogs 与 mods/resourcepacks/shaderpacks 共用同一个 QML 文件：
        // Loader 的 source 不变时不会重建，直接改分区属性即可复用同一个分区实例。
        var samePane = root.paneSourceFor(key) === root.paneSourceFor(root.currentSection)
        root.currentSection = key
        if (samePane && paneLoader.item)
            root.configurePane(paneLoader.item, key)
    }

    function paneSourceFor(section) {
        if (section === "logs" || section === "otherLogs")
            return "InstanceLogPane.qml"
        if (section === "version")
            return "InstanceVersionPane.qml"
        if (section === "mods" || section === "resourcepacks" || section === "shaderpacks")
            return "InstanceFilesPane.qml"
        if (section === "notes")
            return "InstanceNotesPane.qml"
        if (section === "worlds")
            return "InstanceWorldsPane.qml"
        if (section === "servers")
            return "InstanceServersPane.qml"
        if (section === "screenshots")
            return "InstanceScreenshotsPane.qml"
        if (section === "settings")
            return "InstanceSettingsPane.qml"
        return ""
    }

    function configurePane(item, section) {
        if (!item)
            return
        // 先设 group/folder 再设 instanceId：分区只在拿到实例 id 后读取一次，避免重复加载。
        if (section === "logs" || section === "otherLogs")
            item.group = section === "otherLogs" ? "other" : "game"
        if (section === "mods" || section === "resourcepacks" || section === "shaderpacks")
            item.folder = section
        if (section === "version" && "exportHandler" in item)
            item.exportHandler = function() { root.openExportWindow() }
        item.instanceId = root.instanceId
    }

    function launchGame() {
        root.errorMessage = ""
        root.failureText = ""
        root.suggestionText = ""
        root.logExcerpt = ""
        root.showFailure = false
        if (!root.instanceExists) {
            root.errorMessage = "实例已不存在或已被删除，无法启动。"
            return
        }
        if (!root.controller || typeof root.controller.launchInstance !== "function") {
            root.errorMessage = "当前版本不支持按实例启动。"
            return
        }
        root.launchedHere = true
        if (!root.controller.launchInstance(root.instanceId)) {
            root.failureText = String(root.controller.launchFailureReason || root.controller.actionError || "启动失败，请查看日志。")
            root.suggestionText = String(root.controller.launchSuggestion || "")
            root.logExcerpt = String(root.controller.launchLogExcerpt || "")
            root.showFailure = true
        }
    }

    function askStop() {
        if (!root.running)
            return
        stopDialog.open()
    }

    function confirmStop() {
        root.errorMessage = ""
        if (!root.controller || typeof root.controller.stopInstance !== "function") {
            root.errorMessage = "当前版本不支持按实例结束进程。"
            return
        }
        if (!root.controller.stopInstance(root.instanceId))
            root.errorMessage = String(root.controller.actionError || "无法结束游戏进程。")
    }

    // 导出 LQJ：按需创建 PackExportWindow（required instanceId），传入后 show()；关闭/销毁由本窗口清理。
    function openExportWindow() {
        root.errorMessage = ""
        if (root.exportWindow) {
            if (!root.exportWindow.visible)
                root.exportWindow.show()
            root.exportWindow.raise()
            return
        }
        if (!root.exportComponent)
            root.exportComponent = Qt.createComponent(Qt.resolvedUrl("PackExportWindow.qml"))
        if (!root.exportComponent || root.exportComponent.status !== Component.Ready) {
            root.errorMessage = "无法打开导出 LQJ 窗口：导出组件不可用。"
            return
        }
        var win = root.exportComponent.createObject(null, { "instanceId": root.instanceId })
        if (!win) {
            root.errorMessage = "无法打开导出 LQJ 窗口。"
            return
        }
        root.exportWindow = win
        win.closing.connect(function(close) {
            if (root.exportWindow === win)
                root.exportWindow = null
            Qt.callLater(function() {
                if (win && typeof win.destroy === "function")
                    win.destroy()
            })
        })
        win.show()
        win.raise()
    }

    function closeExportWindow() {
        if (root.exportWindow) {
            root.exportWindow.close()
            root.exportWindow = null
        }
    }

    function open() {
        root.show()
        root.raise()
    }

    onClosing: function(close) {
        // 关闭实例窗口时一并关闭它打开的导出窗口；游戏进程继续运行，由主窗口/首页控制。
        root.closeExportWindow()
    }
    onInstanceIdChanged: root.refreshDetails()
    Component.onCompleted: root.refreshDetails()

    Connections {
        target: root.controller
        function onInstancesChanged() { root.refreshDetails() }
        function onLaunchChanged() {
            if (!root.controller)
                return
            var state = String(root.controller.launchState || "")
            if (state === "running") {
                root.launchedHere = false
                root.showFailure = false
                root.failureText = ""
                root.suggestionText = ""
                root.logExcerpt = ""
                root.errorMessage = ""
            } else if (state === "preparing") {
                root.showFailure = false
                root.errorMessage = ""
            } else if (state === "failed" && root.launchedHere) {
                root.failureText = String(root.controller.launchFailureReason || root.controller.actionError || "启动失败，请查看日志。")
                root.suggestionText = String(root.controller.launchSuggestion || "")
                root.logExcerpt = String(root.controller.launchLogExcerpt || "")
                root.showFailure = true
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // ---- 头部：图标、名称、分组、版本与运行状态 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.largeSpacing

            Kirigami.Icon {
                visible: !root.iconIsImage
                source: root.iconName.length > 0 && !root.iconIsImage ? root.iconName : "package-x-generic"
                implicitWidth: Kirigami.Units.iconSizes.large
                implicitHeight: Kirigami.Units.iconSizes.large
                color: Kirigami.Theme.textColor
            }
            Image {
                visible: root.iconIsImage
                source: root.iconIsImage ? (root.iconName.indexOf("file:") === 0 ? root.iconName : "file://" + root.iconName) : ""
                sourceSize: Qt.size(Kirigami.Units.iconSizes.large, Kirigami.Units.iconSizes.large)
                fillMode: Image.PreserveAspectFit
                Layout.preferredWidth: Kirigami.Units.iconSizes.large
                Layout.preferredHeight: Kirigami.Units.iconSizes.large
                cache: false
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing / 2
                RowLayout {
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        objectName: "instanceTitle"
                        level: 1
                        text: root.detailName.length > 0 ? root.detailName : (root.instanceExists ? "游戏实例" : "实例不存在")
                        elide: Text.ElideRight
                        Layout.maximumWidth: Kirigami.Units.gridUnit * 26
                    }
                    Rectangle {
                        objectName: "instanceGroupChip"
                        visible: root.groupName.length > 0
                        radius: Kirigami.Units.cornerRadius
                        color: Kirigami.Theme.highlightColor
                        implicitWidth: groupLabel.implicitWidth + Kirigami.Units.smallSpacing * 2
                        implicitHeight: groupLabel.implicitHeight + Kirigami.Units.smallSpacing
                        QQC2.Label {
                            id: groupLabel
                            anchors.centerIn: parent
                            text: root.groupName
                            color: Kirigami.Theme.highlightedTextColor
                            font: Kirigami.Theme.smallFont
                        }
                    }
                    QQC2.Label {
                        objectName: "instanceRunningBadge"
                        font: Kirigami.Theme.smallFont
                        color: root.running ? Kirigami.Theme.positiveTextColor
                               : (root.preparing ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.disabledTextColor)
                        text: root.runningBadgeText
                    }
                }
                QQC2.Label {
                    objectName: "instanceVersionLine"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    color: Kirigami.Theme.neutralTextColor
                    font: Kirigami.Theme.smallFont
                    text: {
                        if (!root.instanceExists)
                            return "实例已不存在或已被删除；窗口仍固定于实例 ID：" + root.instanceId
                        var parts = []
                        parts.push("Minecraft " + (root.gameVersion.length > 0 ? root.gameVersion : "未知版本"))
                        if (root.loaderText.length > 0) parts.push(root.loaderText)
                        parts.push("实例 ID：" + root.instanceId)
                        return parts.join(" · ")
                    }
                }
            }
            QQC2.Button {
                objectName: "instanceHeaderCloseButton"
                text: "关闭"
                icon.name: "window-close"
                onClicked: root.close()
            }
        }

        // ---- 主体：左侧分区列表 + 右侧内容 ----
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Kirigami.Units.largeSpacing

            Rectangle {
                Layout.preferredWidth: Kirigami.Units.gridUnit * 11
                Layout.fillHeight: true
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.backgroundColor

                // 11 项分区在 580 高度下需完整可见：项高 2.4→2.0 gridUnit，并放入可滚动容器以承受字体放大。
                QQC2.ScrollView {
                    id: navScroll
                    anchors.fill: parent
                    anchors.margins: Kirigami.Units.smallSpacing
                    clip: true
                    contentWidth: availableWidth
                    contentHeight: navColumn.implicitHeight

                    ColumnLayout {
                        id: navColumn
                        width: navScroll.availableWidth
                        spacing: 2

                        Repeater {
                            model: root.sections
                            delegate: Rectangle {
                                id: navItem
                                objectName: "instanceNav-" + modelData.key
                                Layout.fillWidth: true
                                Layout.preferredHeight: Kirigami.Units.gridUnit * 2.0
                                radius: Kirigami.Units.cornerRadius
                                readonly property bool selected: root.currentSection === modelData.key
                                color: selected ? Kirigami.Theme.highlightColor
                                                : (navMouse.containsMouse ? Kirigami.Theme.backgroundColor : "transparent")
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Kirigami.Units.smallSpacing * 1.5
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    Kirigami.Icon {
                                        source: modelData.icon
                                        implicitWidth: Kirigami.Units.iconSizes.small
                                        implicitHeight: Kirigami.Units.iconSizes.small
                                        color: navItem.selected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                    }
                                    QQC2.Label {
                                        Layout.fillWidth: true
                                        text: modelData.label
                                        elide: Text.ElideRight
                                        color: navItem.selected ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                    }
                                }
                                MouseArea {
                                    id: navMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: root.selectSection(modelData.key)
                                }
                            }
                        }
                        Item { Layout.fillHeight: true }
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: Kirigami.Units.largeSpacing

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Loader {
                        id: paneLoader
                        anchors.fill: parent
                        active: root.instanceExists
                        source: root.instanceExists ? root.paneSourceFor(root.currentSection) : ""
                        onLoaded: root.configurePane(item, root.currentSection)
                    }

                    // 实例在窗口打开期间被删除：保持窗口固定于原 ID，明确说明并停止显示旧数据。
                    ColumnLayout {
                        anchors.centerIn: parent
                        visible: !root.instanceExists
                        spacing: Kirigami.Units.smallSpacing
                        Kirigami.Icon {
                            Layout.alignment: Qt.AlignHCenter
                            source: "dialog-warning"
                            implicitWidth: Kirigami.Units.iconSizes.large
                            implicitHeight: Kirigami.Units.iconSizes.large
                            color: Kirigami.Theme.neutralTextColor
                        }
                        QQC2.Label {
                            objectName: "instanceMissingLabel"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.neutralTextColor
                            text: "实例「" + root.instanceId + "」已不存在或已被删除。\n本窗口不会切换到其他实例；请关闭窗口。"
                        }
                    }
                }

                // ---- 启动失败诊断（放在右侧内容列，不再覆盖左侧分区导航） ----
                Rectangle {
                    objectName: "instanceFailureBox"
                    Layout.fillWidth: true
                    visible: root.showFailure && root.failureText.length > 0
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.negativeBackgroundColor
                    border.width: 1
                    border.color: Kirigami.Theme.negativeTextColor
                    implicitHeight: failureColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                    ColumnLayout {
                        id: failureColumn
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: Kirigami.Units.smallSpacing * 2
                        anchors.rightMargin: Kirigami.Units.smallSpacing * 2
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Label {
                            objectName: "instanceFailureReason"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.negativeTextColor
                            text: "启动失败：" + root.failureText
                        }
                        QQC2.Label {
                            objectName: "instanceFailureSuggestion"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.textColor
                            visible: root.suggestionText.length > 0
                            text: root.suggestionText
                        }
                        QQC2.Label {
                            objectName: "instanceFailureExcerpt"
                            Layout.fillWidth: true
                            wrapMode: Text.WrapAnywhere
                            visible: root.logExcerpt.length > 0
                            font: Kirigami.Theme.smallFont
                            elide: Text.ElideRight
                            maximumLineCount: 3
                            color: Kirigami.Theme.neutralTextColor
                            text: root.logExcerpt
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            QQC2.Button {
                                objectName: "instanceFailureLogsButton"
                                text: "查看启动日志"
                                icon.name: "text-x-generic"
                                onClicked: {
                                    root.showFailure = false
                                    root.selectSection("otherLogs")
                                }
                            }
                            Item { Layout.fillWidth: true }
                            QQC2.Button {
                                objectName: "instanceFailureDismissButton"
                                text: "知道了"
                                onClicked: root.showFailure = false
                            }
                        }
                    }
                }
            }
        }

        // ---- 底部：状态、导出 LQJ、启动、结束进程（确认）、关闭 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing

            QQC2.Label {
                objectName: "instanceStatusLabel"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font: Kirigami.Theme.smallFont
                color: root.errorMessage.length > 0 ? Kirigami.Theme.negativeTextColor
                       : (root.running ? Kirigami.Theme.positiveTextColor : Kirigami.Theme.neutralTextColor)
                text: root.statusText
            }
            QQC2.Button {
                objectName: "instanceExportLqjButton"
                text: "导出 LQJ…"
                icon.name: "archive-insert"
                enabled: root.instanceExists
                onClicked: root.openExportWindow()
            }
            QQC2.Button {
                objectName: "instanceLaunchButton"
                highlighted: !root.running && !root.preparing
                enabled: root.instanceExists && !root.running && !root.preparing && root.otherRunningId.length === 0
                icon.name: root.preparing ? "media-playback-start" : "media-playback-start"
                text: root.running ? "游戏运行中" : (root.preparing ? "正在启动…" : "启动游戏")
                onClicked: root.launchGame()
            }
            QQC2.Button {
                objectName: "instanceStopButton"
                text: "结束进程"
                icon.name: "process-stop"
                enabled: root.running
                onClicked: root.askStop()
            }
            QQC2.Button {
                objectName: "instanceCloseButton"
                text: "关闭"
                icon.name: "window-close"
                onClicked: root.close()
            }
        }
    }

    // 结束进程前的二次确认：终止游戏可能丢失未保存的世界进度。
    QQC2.Dialog {
        id: stopDialog
        objectName: "instanceStopDialog"
        title: "结束游戏进程"
        modal: true
        anchors.centerIn: QQC2.Overlay.overlay
        closePolicy: QQC2.Popup.CloseOnEscape
        width: Math.min(Kirigami.Units.gridUnit * 26, parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 26)
        padding: Kirigami.Units.largeSpacing
        contentItem: ColumnLayout {
            spacing: Kirigami.Units.largeSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 3
                text: "确定结束「" + (root.detailName.length > 0 ? root.detailName : root.instanceId) + "」的游戏进程？"
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: "结束进程会立即终止游戏，未保存的世界进度可能丢失。游戏进程会先被正常请求退出，随后被强制结束。"
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "instanceStopCancelButton"
                    text: "取消"
                    onClicked: stopDialog.close()
                }
                QQC2.Button {
                    objectName: "instanceStopConfirmButton"
                    text: "结束进程"
                    highlighted: true
                    onClicked: {
                        stopDialog.close()
                        root.confirmStop()
                    }
                }
            }
        }
    }
}
