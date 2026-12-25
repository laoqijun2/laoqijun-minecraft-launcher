// 实例管理：实例列表、当前实例操作（启动/指派 Java/打开目录/删除确认）、新建实例与导入本地游戏。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../dialogs"

Kirigami.ScrollablePage {
    id: page
    objectName: "page-instances"
    title: "实例管理"

    property var controller: (typeof instances !== "undefined" ? instances : null)
    property var appController: (typeof app !== "undefined" ? app : null)

    function navigate(target) {
        if (page.appController && typeof page.appController.navigate === "function")
            page.appController.navigate(target)
    }

    function readyColor(state) {
        if (state === "ready") return Kirigami.Theme.positiveTextColor
        if (state === "problem") return Kirigami.Theme.negativeTextColor
        return Kirigami.Theme.neutralTextColor
    }

    // 导入对话框按需创建（首次打开才实例化，避免首帧构造整组文件选择/列表控件，降低启动耗时与空闲占用）。
    function prepareImportDialog(dialog) {
        if (dialog.controller) {
            dialog.controller.reset()
            if (page.controller) {
                var source = page.controller.currentInstanceVersionDirectory
                if (!source)
                    source = page.controller.gamePath
                if (source)
                    dialog.controller.sourcePath = source
            }
        }
    }
    function openImportDialog() {
        if (importLoader.item) {
            page.prepareImportDialog(importLoader.item)
            importLoader.item.open()
        } else {
            importLoader.active = true
        }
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

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Kirigami.Units.largeSpacing
        anchors.rightMargin: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // ---- 实例列表 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 2
                        text: "游戏实例"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Button {
                        objectName: "importButton"
                        text: "导入本地游戏"
                        icon.name: "document-import"
                        onClicked: page.openImportDialog()
                    }
                }

                // 空态：还没有实例时引导去下载或导入。
                ColumnLayout {
                    Layout.fillWidth: true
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
                        text: "还没有游戏实例"
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: "先下载并安装一个游戏版本，或者导入本地已有的游戏目录/实验版压缩包；导入只复制选定的存档、模组和配置。"
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "emptyDownloadButton"
                            text: "去下载版本"
                            highlighted: true
                            icon.name: "download"
                            onClicked: page.navigate("download")
                        }
                        QQC2.Button {
                            objectName: "emptyImportButton"
                            text: "导入本地游戏"
                            icon.name: "document-import"
                            onClicked: page.openImportDialog()
                        }
                    }
                }

                ListView {
                    id: instanceList
                    objectName: "instancesList"
                    Layout.fillWidth: true
                    Layout.preferredHeight: contentHeight
                    interactive: false
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.controller ? page.controller.hasInstances : false
                    model: page.controller ? page.controller.model : null
                    delegate: Kirigami.AbstractCard {
                        required property string instanceId
                        required property string name
                        required property string gameVersion
                        required property string loaderText
                        required property string javaText
                        required property string readyState
                        required property string readyText
                        required property int problemCount
                        required property bool selected
                        width: ListView.view ? ListView.view.width : 0
                        contentItem: ColumnLayout {
                            spacing: Kirigami.Units.smallSpacing
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    font.bold: true
                                    color: Kirigami.Theme.textColor
                                    text: name
                                }
                                Rectangle {
                                    visible: selected
                                    radius: Kirigami.Units.smallSpacing
                                    color: Kirigami.Theme.highlightColor
                                    implicitWidth: selectedLabel.implicitWidth + Kirigami.Units.largeSpacing
                                    implicitHeight: selectedLabel.implicitHeight + Kirigami.Units.smallSpacing
                                    QQC2.Label {
                                        id: selectedLabel
                                        anchors.centerIn: parent
                                        text: "当前选中"
                                        color: Kirigami.Theme.highlightedTextColor
                                        font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                                    }
                                }
                                Rectangle {
                                    radius: Kirigami.Units.smallSpacing
                                    color: Kirigami.Theme.alternateBackgroundColor
                                    border.width: 1
                                    border.color: page.readyColor(readyState)
                                    implicitWidth: readyLabel.implicitWidth + Kirigami.Units.largeSpacing
                                    implicitHeight: readyLabel.implicitHeight + Kirigami.Units.smallSpacing
                                    QQC2.Label {
                                        id: readyLabel
                                        anchors.centerIn: parent
                                        text: readyText + (problemCount > 0 ? "（" + problemCount + " 项）" : "")
                                        color: page.readyColor(readyState)
                                        font.pointSize: Math.max(9, Kirigami.Theme.defaultFont.pointSize - 1)
                                    }
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    color: Kirigami.Theme.neutralTextColor
                                    text: "Minecraft " + gameVersion + " · " + loaderText
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Button {
                                    objectName: "selectInstanceButton"
                                    text: selected ? "已选中" : "选择"
                                    enabled: !selected
                                    onClicked: {
                                        if (page.controller)
                                            page.controller.selectInstance(instanceId)
                                    }
                                }
                            }
                            QQC2.Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: Kirigami.Theme.neutralTextColor
                                text: javaText
                            }
                        }
                    }
                }
            }
        }

        // ---- 当前实例操作区 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            visible: page.controller ? page.controller.currentInstanceId.length > 0 : false
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 3
                    text: "当前实例操作"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    objectName: "currentInstanceTitle"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: page.controller
                          ? page.controller.currentInstanceName + " · Minecraft " + page.controller.currentInstanceGameVersion
                            + " · " + page.controller.currentInstanceLoaderText
                          : ""
                }
                QQC2.Label {
                    objectName: "instancesCurrentJava"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller ? page.controller.currentInstanceJavaText : ""
                    QQC2.ToolTip.visible: currentJavaHover.hovered && text.length > 0
                    QQC2.ToolTip.text: page.controller ? page.controller.currentInstanceJavaTip : ""
                    HoverHandler { id: currentJavaHover }
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "启动使用该实例自己的存档、模组和配置；共享游戏文件与 Java 只读复用。"
                }
                QQC2.Label { text: "Java 路径（用于「指定此 Java」）" }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: assignJavaField
                        objectName: "assignJavaPathField"
                        Layout.fillWidth: true
                        placeholderText: "留空则跟随检查结果；可填 Java 可执行文件或安装目录"
                        text: page.controller ? page.controller.javaPath : ""
                        onTextEdited: {
                            if (page.controller)
                                page.controller.javaPath = text
                        }
                    }
                    QQC2.Button {
                        objectName: "assignJavaBrowseButton"
                        text: "选择 Java"
                        icon.name: "application-x-executable"
                        onClicked: assignJavaDialog.open()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "launchInstanceButton"
                        text: "启动"
                        highlighted: true
                        icon.name: "media-playback-start"
                        onClicked: {
                            if (!page.controller)
                                return
                            // 已就绪且可启动时直接发起启动，再回首页看阶段/日志；否则回首页查看检查状态。
                            if (page.controller.canLaunch) {
                                page.controller.launch()
                                page.actionMessage = "已开始启动；阶段与日志见首页。"
                            } else {
                                page.actionMessage = "请先在首页完成检查并处理问题，再启动游戏。"
                            }
                            page.navigate("home")
                        }
                    }
                    QQC2.Button {
                        objectName: "assignJavaButton"
                        text: "指定此 Java"
                        icon.name: "applications-engineering"
                        enabled: page.controller ? page.controller.canAssignJava : false
                        onClicked: {
                            if (page.controller)
                                page.controller.assignJava()
                        }
                    }
                    QQC2.Button {
                        objectName: "followJavaButton"
                        text: "跟随检查结果"
                        icon.name: "view-refresh"
                        enabled: page.controller ? page.controller.canFollowJava : false
                        onClicked: {
                            if (page.controller)
                                page.controller.followCheckedJava()
                        }
                    }
                    Item { Layout.fillWidth: true }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "openFolderButton"
                        text: "打开实例目录"
                        icon.name: "folder-open"
                        onClicked: {
                            if (page.controller)
                                page.controller.openInstanceFolder()
                        }
                    }
                    Item { Layout.fillWidth: true }
                    DangerButton {
                        objectName: "deleteInstanceButton"
                        text: "删除实例"
                        onClicked: {
                            if (!page.controller)
                                return
                            deleteDialog.targetId = page.controller.currentInstanceId
                            deleteDialog.targetName = page.controller.currentInstanceName
                            deleteDialog.open()
                        }
                    }
                }

                // 指定的 Java 不兼容时，控制器给出可用的兼容运行时；点一下只为当前实例指派。
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: page.controller ? page.controller.compatibleJavaChoices.length > 0 : false
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: "兼容的 Java 运行时（点击即只为当前实例指派）："
                    }
                    Repeater {
                        model: page.controller ? page.controller.compatibleJavaChoices : []
                        delegate: QQC2.Button {
                            required property var modelData
                            Layout.fillWidth: true
                            text: modelData.title
                            icon.name: "applications-engineering"
                            onClicked: {
                                if (page.controller)
                                    page.controller.assignJava(modelData.executable)
                            }
                        }
                    }
                }

                QQC2.Label {
                    objectName: "instancesActionMessage"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: text.length > 0
                    color: Kirigami.Theme.negativeTextColor
                    text: page.controller ? page.controller.actionError : ""
                }
                QQC2.Label {
                    objectName: "instancesStatusText"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: page.controller ? page.controller.statusText : ""
                }
            }
        }

        // ---- 新建实例 ----
        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 3
                    text: "新建实例"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    objectName: "createInstanceHint"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: page.controller && !page.controller.ready ? Kirigami.Theme.neutralTextColor : Kirigami.Theme.neutralTextColor
                    text: page.controller && page.controller.ready
                          ? "基于当前已检查的版本：" + page.controller.reportSummary + "。实例只保存自己的存档、模组和配置，共享游戏文件与 Java。"
                          : "请先在首页完成文件检查；未就绪时为当前版本新建实例需要先检查通过。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: newInstanceNameField
                        objectName: "newInstanceNameField"
                        Layout.fillWidth: true
                        placeholderText: "实例名称（留空则使用当前版本号）"
                        enabled: page.controller ? page.controller.ready : false
                        onAccepted: {
                            if (page.controller && page.controller.ready) {
                                if (page.controller.createInstance(text))
                                    newInstanceNameField.text = ""
                            }
                        }
                    }
                    QQC2.Button {
                        objectName: "createInstanceButton"
                        text: "新建实例"
                        highlighted: true
                        icon.name: "list-add"
                        enabled: page.controller ? page.controller.ready : false
                        onClicked: {
                            if (page.controller && page.controller.createInstance(newInstanceNameField.text))
                                newInstanceNameField.text = ""
                        }
                    }
                }
            }
        }
    }

    // 删除确认：默认不删除，只有明确点「删除实例」才删除；确认框使用 destructive 样式。
    QQC2.Dialog {
        id: deleteDialog
        objectName: "deleteInstanceDialog"
        title: "删除游戏实例"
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
                text: "删除实例「" + deleteDialog.targetName + "」？只会删除它自己的存档、模组和配置；共享的游戏文件和 Java 保留。"
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: "此操作不可撤销；其他实例与共享资源不受影响。"
            }
        }
        footer: RowLayout {
            spacing: Kirigami.Units.smallSpacing
            Item { Layout.fillWidth: true }
            QQC2.Button {
                objectName: "cancelDeleteButton"
                text: "取消"
                focus: true
                onClicked: deleteDialog.close()
            }
            DangerButton {
                objectName: "confirmDeleteButton"
                text: "删除实例"
                onClicked: {
                    if (page.controller && deleteDialog.targetId.length > 0)
                        page.controller.deleteInstance(deleteDialog.targetId)
                    deleteDialog.close()
                }
            }
        }
    }

    FileDialog {
        id: assignJavaDialog
        title: "选择 Java 可执行文件"
        nameFilters: ["Java 可执行文件 (*)", "所有文件 (*)"]
        onAccepted: {
            if (!page.controller)
                return
            page.controller.javaPath = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
        }
    }

    Connections {
        target: page.controller
        function onJavaPathChanged() {
            if (page.controller && assignJavaField.text !== page.controller.javaPath)
                assignJavaField.text = page.controller.javaPath
        }
    }

    property string actionMessage: ""
    Loader {
        id: importLoader
        objectName: "importDialogLoader"
        active: false
        source: "../dialogs/ImportDialog.qml"
        onLoaded: {
            page.prepareImportDialog(item)
            item.open()
        }
    }
}
