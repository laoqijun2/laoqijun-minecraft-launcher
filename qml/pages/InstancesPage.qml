// 实例页：真实的游戏实例列表（图标、分组、版本）；顶部「添加实例」「导入」与右下角启动固定在页面两端，
// 只有中间实例列表在 ListView 内滚动；实例很多时按钮始终留在窗口内，实例很少时启动仍在右下角。
// 单击选中、右下角启动（调用 instances.launchInstance(id)）、双击打开实例管理窗口；
// 保留打开目录、删除与本地导入。管理/新建窗口由主窗口动态创建，这里用 Window.window 的
// openInstanceWindow/openNewInstanceWindow 能力做软连接，测试或独立加载时可回退到信号。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../dialogs"
import "../Format.js" as Format

Kirigami.Page {
    id: page
    objectName: "page-instances"
    title: qsTrId("home.nav.instances")
    // 页面内边距由 Page 的 contentItem 处理；ColumnLayout 填满内容区，顶部与底部操作不随列表滚动。
    padding: Kirigami.Units.largeSpacing

    property var controller: (typeof instances !== "undefined" ? instances : null)
    property var appController: (typeof app !== "undefined" ? app : null)
    // 操作失败提示保存“文案工厂 + 原始动态文本”，展示为只读绑定；切换界面语言后随重译自动刷新。
    property var actionSpec: null
    property string actionRaw: ""
    readonly property string actionMessage: page.actionRaw.length > 0 ? page.actionRaw : (page.actionSpec ? page.actionSpec() : "")

    function setActionMessage(spec, raw) {
        page.actionSpec = spec || null
        page.actionRaw = raw || ""
    }
    // 双击识别：选中会刷新模型并重建行委托，不能依赖委托内自身累计两次点击；
    // 记录最近一次单击的实例与时间，短时间内再次单击同一实例即视为双击打开管理。
    property string lastClickId: ""
    property double lastClickTime: 0
    // 独立加载/测试且主窗口未提供窗口管理时的回退信号。
    signal newInstanceRequested()
    signal instanceManageRequested(string instanceId)

    readonly property string selectedId: page.controller && page.controller.currentInstanceId
                                          ? page.controller.currentInstanceId : ""
    // runningInstanceId 在启动准备阶段也会指向目标实例；以 launchState 区分准备中与运行中。
    readonly property bool selectedRunning: page.controller && page.selectedId.length > 0
                                            && page.controller.runningInstanceId === page.selectedId
                                            && page.controller.launchState !== "preparing"
    readonly property bool selectedPreparing: page.controller && page.selectedId.length > 0
                                              && page.controller.launchState === "preparing"
                                              && (page.controller.runningInstanceId === page.selectedId
                                                  || page.controller.runningInstanceId === "")
    readonly property bool launchBusy: page.selectedRunning || page.selectedPreparing
    // 固定行高：ListView 只滚动自身视口，不把 contentHeight 回馈给页面布局（避免高度塌成 0）。
    readonly property real instanceRowHeight: Kirigami.Units.gridUnit * 4.6

    function navigate(target) {
        if (page.appController && typeof page.appController.navigate === "function")
            page.appController.navigate(target)
    }
    function requestNewInstance() {
        page.setActionMessage(null, "")
        var host = Window.window
        if (host && typeof host.openNewInstanceWindow === "function") {
            host.openNewInstanceWindow("custom")
            return
        }
        page.newInstanceRequested()
    }
    function requestInstanceManage(instanceId) {
        page.setActionMessage(null, "")
        if (!instanceId || instanceId.length === 0)
            return
        var host = Window.window
        if (host && typeof host.openInstanceWindow === "function") {
            host.openInstanceWindow(instanceId)
            return
        }
        page.instanceManageRequested(instanceId)
    }
    function selectInstance(instanceId) {
        page.setActionMessage(null, "")
        if (page.controller && instanceId && instanceId.length > 0)
            page.controller.selectInstance(instanceId)
    }
    // 行单击：命中双击间隔内的同一实例则打开管理，否则选中。
    function handleRowClick(instanceId) {
        if (!instanceId || instanceId.length === 0)
            return
        var now = Date.now()
        if (instanceId === page.lastClickId && now - page.lastClickTime < 450) {
            page.lastClickId = ""
            page.lastClickTime = 0
            page.requestInstanceManage(instanceId)
            return
        }
        page.lastClickId = instanceId
        page.lastClickTime = now
        page.selectInstance(instanceId)
    }
    function openImportDialog() {
        page.setActionMessage(null, "")
        importLoader.open()
    }
    function openSelectedFolder() {
        page.setActionMessage(null, "")
        if (!page.controller || page.selectedId.length === 0)
            return
        if (!page.controller.openInstanceFolder(page.selectedId))
            page.setActionMessage(page.controller.actionError ? null : function() { return qsTrId("home.common.openFolderFailed") },
                                  page.controller.actionError || "")
    }
    function launchSelected() {
        page.setActionMessage(null, "")
        if (!page.controller || page.selectedId.length === 0)
            return
        if (page.selectedRunning) {
            if (typeof page.controller.stopInstance === "function")
                page.controller.stopInstance(page.selectedId)
            else
                page.controller.cancelLaunch()
            return
        }
        if (page.selectedPreparing) {
            if (typeof page.controller.stopInstance === "function")
                page.controller.stopInstance(page.selectedId)
            else
                page.controller.cancelLaunch()
            return
        }
        var ok = false
        if (typeof page.controller.launchInstance === "function")
            ok = page.controller.launchInstance(page.selectedId)
        else
            ok = page.controller.launch()
        if (!ok)
            page.setActionMessage(page.controller.actionError ? null : function() { return qsTrId("home.common.launchFailed") },
                                  page.controller.actionError || "")
    }

    function launchButtonText() {
        if (page.selectedRunning) return qsTrId("home.common.stopGame")
        if (page.selectedPreparing) return qsTrId("home.common.cancelStart")
        return qsTrId("home.launch")
    }
    function openDeleteDialog() {
        if (!page.controller || page.selectedId.length === 0)
            return
        deleteDialog.targetId = page.selectedId
        deleteDialog.targetName = page.controller.currentInstanceName
        deleteDialog.open()
    }

    // destructive 按钮：使用主题负向色（不写死颜色值），与普通按钮明显区分。
    component DangerButton: QQC2.Button {
        id: danger
        icon.name: "edit-delete"
        background: Rectangle {
            implicitWidth: Kirigami.Units.gridUnit * 8
            implicitHeight: Kirigami.Units.gridUnit * 2
            radius: Kirigami.Units.cornerRadius
            color: danger.down
                   ? Kirigami.Theme.negativeTextColor
                   : danger.hovered
                     ? Qt.darker(Kirigami.Theme.negativeBackgroundColor, 1.15)
                     : Kirigami.Theme.negativeBackgroundColor
            border.width: 1
            border.color: Kirigami.Theme.negativeTextColor
        }
        contentItem: QQC2.Label {
            text: danger.text
            color: danger.down ? Kirigami.Theme.negativeBackgroundColor : Kirigami.Theme.negativeTextColor
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }

    // 页面内容：顶栏 + 中间列表（仅此处滚动）+ 底栏；ColumnLayout 直接填满 Page 内容区。
    ColumnLayout {
        anchors.fill: parent
        spacing: Kirigami.Units.largeSpacing

        // ---- 顶部固定操作：标题与「添加实例」「导入」 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 2
                text: qsTrId("home.common.gameInstances")
                color: Kirigami.Theme.textColor
            }
            QQC2.Label {
                objectName: "instancesCountLabel"
                visible: page.controller ? page.controller.hasInstances : false
                color: Kirigami.Theme.neutralTextColor
                text: page.controller ? qsTrId("home.instances.count").arg(page.controller.instanceCount) : ""
            }
            QQC2.Button {
                objectName: "addInstanceButton"
                text: qsTrId("home.common.addInstance")
                highlighted: true
                icon.name: "list-add"
                onClicked: page.requestNewInstance()
            }
            QQC2.Button {
                objectName: "importButton"
                text: qsTrId("home.instances.import")
                icon.name: "document-import"
                onClicked: page.openImportDialog()
            }
        }

        // ---- 中间滚动区域：只有实例列表滚动；空态在同一区域居中显示，不参与页面滚动 ----
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            // 空态：还没有实例时引导下载、添加或导入。
            ColumnLayout {
                objectName: "instancesEmptyState"
                anchors.centerIn: parent
                width: Math.min(parent.width, Kirigami.Units.gridUnit * 36)
                spacing: Kirigami.Units.smallSpacing
                visible: page.controller ? !page.controller.hasInstances : true
                Kirigami.Icon {
                    Layout.alignment: Qt.AlignHCenter
                    source: "package-x-generic"
                    implicitWidth: Kirigami.Units.gridUnit * 3
                    implicitHeight: Kirigami.Units.gridUnit * 3
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: qsTrId("home.common.noInstances")
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.instances.empty.note")
                }
                RowLayout {
                    Layout.alignment: Qt.AlignHCenter
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "emptyAddInstanceButton"
                        text: qsTrId("home.common.addInstance")
                        highlighted: true
                        icon.name: "list-add"
                        onClicked: page.requestNewInstance()
                    }
                    QQC2.Button {
                        objectName: "emptyDownloadButton"
                        text: qsTrId("home.common.goToDownload")
                        icon.name: "download"
                        onClicked: page.navigate("download")
                    }
                    QQC2.Button {
                        objectName: "emptyImportButton"
                        text: qsTrId("home.common.importLocalGame")
                        icon.name: "document-import"
                        onClicked: page.openImportDialog()
                    }
                }
            }

            // 实例列表：图标、名称、分组、版本；单击选中，双击打开实例管理。
            // ListView 填满中间可用高度并裁剪内容，只创建视口附近的委托；行高固定，不把内容高度回馈给页面布局。
            ListView {
                id: instancesList
                objectName: "instancesList"
                anchors.fill: parent
                clip: true
                visible: page.controller ? page.controller.hasInstances : false
                spacing: Kirigami.Units.smallSpacing
                boundsBehavior: Flickable.StopAtBounds
                model: page.controller ? page.controller.model : null
                QQC2.ScrollBar.vertical: QQC2.ScrollBar {
                    id: instancesScrollBar
                    policy: QQC2.ScrollBar.AsNeeded
                }
                delegate: Rectangle {
                    id: instanceRow
                    required property string instanceId
                    required property string name
                    required property string gameVersion
                    required property string loaderText
                    required property string javaText
                    required property string readyState
                    required property string readyText
                    required property int problemCount
                    required property bool selected
                    required property string groupName
                    required property string instanceIcon
                    width: ListView.view ? ListView.view.width : 0
                    height: page.instanceRowHeight
                    radius: Kirigami.Units.cornerRadius
                    color: selected ? Kirigami.Theme.alternateBackgroundColor
                                    : (rowHover.hovered ? Kirigami.Theme.alternateBackgroundColor
                                                        : "transparent")
                    border.width: selected ? 1 : 0
                    border.color: Kirigami.Theme.highlightColor

                    readonly property bool isRunning: page.controller && page.controller.runningInstanceId === instanceId
                    HoverHandler { id: rowHover }
                    // 单击选中、双击打开管理：用 MouseArea（双击事件比 TapHandler 更稳定地被测试与平台触发）。
                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton
                        onClicked: page.handleRowClick(instanceRow.instanceId)
                        onDoubleClicked: {
                            page.lastClickId = ""
                            page.lastClickTime = 0
                            page.requestInstanceManage(instanceRow.instanceId)
                        }
                    }
                    Accessible.role: Accessible.ListItem
                    Accessible.name: instanceRow.name
                    Accessible.selected: instanceRow.selected
                    Accessible.onPressAction: page.selectInstance(instanceRow.instanceId)

                    RowLayout {
                        id: rowColumn
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: Kirigami.Units.smallSpacing
                        spacing: Kirigami.Units.smallSpacing
                        Kirigami.Icon {
                            objectName: "instanceIcon_" + instanceRow.instanceId
                            source: instanceRow.instanceIcon.length > 0 ? instanceRow.instanceIcon : "applications-games"
                            implicitWidth: Kirigami.Units.iconSizes.huge
                            implicitHeight: Kirigami.Units.iconSizes.huge
                            color: instanceRow.selected ? Kirigami.Theme.highlightColor : Kirigami.Theme.textColor
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    objectName: "instanceName_" + instanceRow.instanceId
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    font.bold: true
                                    color: Kirigami.Theme.textColor
                                    text: instanceRow.name
                                }
                                Rectangle {
                                    objectName: "instanceGroup_" + instanceRow.instanceId
                                    visible: instanceRow.groupName.length > 0
                                    radius: Kirigami.Units.smallSpacing
                                    color: Kirigami.Theme.backgroundColor
                                    border.width: 1
                                    border.color: Kirigami.Theme.alternateBackgroundColor
                                    implicitWidth: groupLabel.implicitWidth + Kirigami.Units.largeSpacing
                                    implicitHeight: groupLabel.implicitHeight + Kirigami.Units.smallSpacing
                                    QQC2.Label {
                                        id: groupLabel
                                        objectName: "instanceGroupText_" + instanceRow.instanceId
                                        anchors.centerIn: parent
                                        text: instanceRow.groupName
                                        font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                                        color: Kirigami.Theme.textColor
                                    }
                                }
                                Rectangle {
                                    objectName: "instanceRunning_" + instanceRow.instanceId
                                    visible: instanceRow.isRunning
                                    radius: Kirigami.Units.smallSpacing
                                    color: Kirigami.Theme.positiveBackgroundColor
                                    implicitWidth: runningRowLabel.implicitWidth + Kirigami.Units.largeSpacing
                                    implicitHeight: runningRowLabel.implicitHeight + Kirigami.Units.smallSpacing
                                    QQC2.Label {
                                        id: runningRowLabel
                                        anchors.centerIn: parent
                                        text: qsTrId("home.instances.badge.running")
                                        font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                                        color: Kirigami.Theme.positiveTextColor
                                    }
                                }
                                Rectangle {
                                    visible: instanceRow.selected
                                    radius: Kirigami.Units.smallSpacing
                                    color: Kirigami.Theme.highlightColor
                                    implicitWidth: selectedLabel.implicitWidth + Kirigami.Units.largeSpacing
                                    implicitHeight: selectedLabel.implicitHeight + Kirigami.Units.smallSpacing
                                    QQC2.Label {
                                        id: selectedLabel
                                        anchors.centerIn: parent
                                        text: qsTrId("home.instances.badge.selected")
                                        color: Kirigami.Theme.highlightedTextColor
                                        font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                                    }
                                }
                            }
                            QQC2.Label {
                                objectName: "instanceVersion_" + instanceRow.instanceId
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: Kirigami.Theme.neutralTextColor
                                text: "Minecraft " + instanceRow.gameVersion
                                      + (instanceRow.loaderText.length > 0 ? " · " + instanceRow.loaderText : "")
                            }
                            QQC2.Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                visible: text.length > 0
                                font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                                color: Kirigami.Theme.neutralTextColor
                                text: instanceRow.javaText
                            }
                        }
                        QQC2.Button {
                            objectName: "instanceManageButton_" + instanceRow.instanceId
                            text: qsTrId("home.instances.manage")
                            icon.name: "configure"
                            onClicked: page.requestInstanceManage(instanceRow.instanceId)
                        }
                    }
                }
            }
        }

        // ---- 底部固定操作：打开目录、删除；右下角启动 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Button {
                objectName: "openFolderButton"
                text: qsTrId("home.common.openInstanceFolder")
                icon.name: "folder-open"
                enabled: page.selectedId.length > 0
                onClicked: page.openSelectedFolder()
            }
            DangerButton {
                objectName: "deleteInstanceButton"
                text: qsTrId("home.common.deleteInstance")
                enabled: page.selectedId.length > 0 && !page.selectedRunning
                onClicked: page.openDeleteDialog()
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                color: Kirigami.Theme.neutralTextColor
                text: qsTrId("home.instances.hint")
            }
            QQC2.BusyIndicator {
                running: page.selectedPreparing
                visible: running
                implicitWidth: Kirigami.Units.gridUnit
                implicitHeight: Kirigami.Units.gridUnit
            }
            QQC2.Button {
                objectName: "launchInstanceButton"
                text: page.launchButtonText()
                highlighted: true
                icon.name: page.launchBusy ? "process-stop" : "media-playback-start"
                enabled: page.selectedId.length > 0 && page.controller !== null
                onClicked: page.launchSelected()
            }
        }

        QQC2.Label {
            objectName: "instancesLaunchStatus"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: text.length > 0
            color: page.controller && page.controller.launchState === "failed"
                   ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.textColor
            text: {
                if (!page.controller || page.selectedId.length === 0)
                    return ""
                var c = page.controller
                if (c.launchState === "failed" && (c.runningInstanceId === page.selectedId || c.currentInstanceId === page.selectedId))
                    return Format.formatArgs(qsTrId("home.instances.launchFailed"), [
                        c.launchFailureReason || c.actionError || qsTrId("home.instances.launchFailed.unknownReason"),
                        c.launchSuggestion || qsTrId("home.instances.launchFailed.fallbackSuggestion")
                    ])
                if (page.selectedPreparing || page.selectedRunning)
                    return c.launchPhaseText || ""
                return ""
            }
        }

        QQC2.Label {
            objectName: "instancesActionMessage"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: text.length > 0
            color: Kirigami.Theme.negativeTextColor
            text: {
                if (page.actionMessage.length > 0)
                    return page.actionMessage
                return page.controller ? (page.controller.actionError || "") : ""
            }
        }
    }

    // 删除确认：默认不删除，只有明确点「删除实例」才删除。
    QQC2.Dialog {
        id: deleteDialog
        objectName: "deleteInstanceDialog"
        title: qsTrId("home.instances.delete.title")
        modal: true
        anchors.centerIn: QQC2.Overlay.overlay
        closePolicy: QQC2.Popup.CloseOnEscape
        width: Math.min(Kirigami.Units.gridUnit * 30,
                        parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 30)
        padding: Kirigami.Units.largeSpacing
        property string targetId: ""
        property string targetName: ""
        contentItem: ColumnLayout {
            spacing: Kirigami.Units.largeSpacing
            QQC2.Label {
                objectName: "deleteDialogText"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.textColor
                text: qsTrId("home.instances.delete.message").arg(deleteDialog.targetName)
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: qsTrId("home.instances.delete.note")
            }
        }
        footer: RowLayout {
            spacing: Kirigami.Units.smallSpacing
            Item { Layout.fillWidth: true }
            QQC2.Button {
                objectName: "cancelDeleteButton"
                text: qsTrId("home.common.cancel")
                focus: true
                onClicked: deleteDialog.close()
            }
            DangerButton {
                objectName: "confirmDeleteButton"
                text: qsTrId("home.common.deleteInstance")
                onClicked: {
                    if (page.controller && deleteDialog.targetId.length > 0) {
                        if (!page.controller.deleteInstance(deleteDialog.targetId))
                            page.setActionMessage(page.controller.actionError ? null : function() { return qsTrId("home.instances.delete.failed") },
                                                  page.controller.actionError || "")
                    }
                    deleteDialog.close()
                }
            }
        }
    }

    // 本地导入（目录/实验版压缩包）：与首页共用同一个对话框。
    ImportDialogLoader {
        id: importLoader
        instancesController: page.controller
    }
}