// 实例设置分区：使用全局设置（每个实例自己的总开关）、验证游戏完整性、Java 兼容性、Java 指派。
// 三项开关与 Java 指派通过 instances.updateInstance 仅保存到本实例（实例索引）。
// 全局两项来自 SettingsController（settings 上下文），默认开启；开启「使用全局设置」
// 时两项取自全局，关闭时两项完全取自本实例记住的本地值，可反向覆盖全局关闭。
// 修改立即保存，对正在运行的游戏不生效，下次启动生效。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-settings"

    // 全局检查开关（SettingsController：verifyGame / verifyJava，默认开启）。
    readonly property var checkController: (typeof settings !== "undefined" ? settings : null)
    readonly property bool globalVerifyGame: root.checkController ? (root.checkController.verifyGame !== false) : true
    readonly property bool globalVerifyJava: root.checkController ? (root.checkController.verifyJava !== false) : true

    property bool useGlobal: true
    property bool verifyGame: true
    property bool verifyJava: true
    property string javaChoice: ""
    property string javaText: ""
    property string notice: ""
    property string errorText: ""

    // 与 checksettings.h 的 effectiveChecks 一致：跟随全局时用全局值；关闭后按实例本地值执行，
    // 本地值可以反向覆盖全局（关闭全局的验证时，可只为这个实例打开）。
    readonly property bool effectiveVerifyGame: root.useGlobal ? root.globalVerifyGame : root.verifyGame
    readonly property bool effectiveVerifyJava: root.useGlobal ? root.globalVerifyJava : root.verifyJava
    readonly property bool missing: !root.controller || typeof root.controller.instanceDetails !== "function"

    readonly property string globalHint: {
        if (!root.checkController)
            return "跟随全局设置（全局检查设置当前不可用，按默认开启显示：验证游戏完整性与 Java 兼容性）。"
        return "跟随全局设置：当前全局" + (root.globalVerifyGame ? "开启" : "关闭") + "「验证游戏完整性」，"
               + (root.globalVerifyJava ? "开启" : "关闭") + "「Java 兼容性验证」。"
               + "可在启动器「设置」页修改这两项全局设置；它们只影响开启「使用全局设置」的实例。"
    }
    readonly property string javaSummary: {
        if (root.javaChoice.length > 0) {
            return "已指定：" + root.javaChoice + (root.javaText.length > 0 && root.javaText !== root.javaChoice ? "（" + root.javaText + "）" : "")
        }
        return "跟随启动检查结果" + (root.javaText.length > 0 ? "：" + root.javaText : "")
    }

    function sync() {
        if (!root.controller || typeof root.controller.instanceDetails !== "function" || root.instanceId.length === 0) {
            root.useGlobal = true
            root.verifyGame = true
            root.verifyJava = true
            root.javaChoice = ""
            root.javaText = ""
            return
        }
        var data = root.controller.instanceDetails(root.instanceId)
        if (!data || data.id === undefined || data.id === null || String(data.id).length === 0) {
            root.useGlobal = true
            root.verifyGame = true
            root.verifyJava = true
            root.javaChoice = ""
            root.javaText = ""
            return
        }
        root.useGlobal = data.useGlobalChecks !== false
        root.verifyGame = data.verifyGame !== false
        root.verifyJava = data.verifyJava !== false
        root.javaChoice = data.javaChoice !== undefined && data.javaChoice !== null ? String(data.javaChoice) : ""
        root.javaText = data.javaText !== undefined && data.javaText !== null ? String(data.javaText) : ""
    }

    function applyLocal(values) {
        if (!values) return
        if ("useGlobalChecks" in values) root.useGlobal = values.useGlobalChecks === true
        if ("verifyGame" in values) root.verifyGame = values.verifyGame === true
        if ("verifyJava" in values) root.verifyJava = values.verifyJava === true
        if ("javaChoice" in values) root.javaChoice = values.javaChoice !== undefined && values.javaChoice !== null ? String(values.javaChoice) : ""
    }

    function saveValues(values) {
        if (!root.controller || typeof root.controller.updateInstance !== "function" || root.instanceId.length === 0) {
            root.errorText = "当前版本不支持修改实例设置。"
            root.notice = ""
            return false
        }
        var previous = {
            useGlobalChecks: root.useGlobal,
            verifyGame: root.verifyGame,
            verifyJava: root.verifyJava,
            javaChoice: root.javaChoice
        }
        // 先乐观应用，让开关/绑定立即反映选择；保存失败再恢复。
        root.applyLocal(values)
        root.errorText = ""
        root.notice = ""
        if (root.controller.updateInstance(root.instanceId, values)) {
            root.notice = "已保存实例设置，下次启动生效。"
            root.sync()
            return true
        }
        root.errorText = root.controllerError("无法保存实例设置。")
        root.notice = ""
        root.applyLocal(previous)
        root.sync()
        return false
    }

    function chooseJavaPath(path) {
        if (!path || path.length === 0) {
            root.errorText = "没有选择 Java 可执行文件。"
            return
        }
        root.saveValues({ "javaChoice": path })
    }

    onInstanceIdChanged: root.sync()
    Component.onCompleted: root.sync()

    Connections {
        target: root.controller
        function onInstancesChanged() { root.sync() }
    }

    QQC2.ScrollView {
        id: scroll
        anchors.fill: parent
        clip: true
        contentWidth: availableWidth

        ColumnLayout {
            width: scroll.availableWidth
            spacing: Kirigami.Units.largeSpacing

            Kirigami.Heading {
                Layout.fillWidth: true
                level: 2
                text: "启动前检查与 Java"
            }

            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font: Kirigami.Theme.smallFont
                color: Kirigami.Theme.neutralTextColor
                text: "以下设置只属于这个实例，修改后立即保存；只影响之后的启动，不会打断正在运行的游戏。"
            }

            // ---- 使用全局设置（每个实例自己的总开关） ----
            Rectangle {
                Layout.fillWidth: true
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                implicitHeight: globalColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                ColumnLayout {
                    id: globalColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Kirigami.Units.smallSpacing * 2
                    anchors.rightMargin: Kirigami.Units.smallSpacing * 2
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Switch {
                        id: useGlobalSwitch
                        objectName: "settingsUseGlobalSwitch"
                        text: "使用全局设置"
                        checked: root.useGlobal
                        enabled: !root.missing
                        // 只切换「使用全局设置」；两项本地值不改写，来回切换时都保留。
                        // 关闭后两项完全按本地值生效，可分别开启或关闭并反向覆盖全局关闭。
                        onToggled: root.saveValues({ "useGlobalChecks": checked })
                    }
                    QQC2.Label {
                        objectName: "settingsGlobalHint"
                        Layout.fillWidth: true
                        Layout.leftMargin: Kirigami.Units.gridUnit * 2.5
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        visible: root.useGlobal
                        text: root.globalHint
                    }
                    QQC2.Label {
                        objectName: "settingsLocalHint"
                        Layout.fillWidth: true
                        Layout.leftMargin: Kirigami.Units.gridUnit * 2.5
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        visible: !root.useGlobal
                        text: "已关闭「使用全局设置」：两项检查完全按本实例记住的本地值执行，可分别开启或关闭，不受全局设置影响；重新打开后本地值仍保留。"
                    }
                }
            }

            // ---- 验证游戏完整性 / Java 兼容性 ----
            Rectangle {
                Layout.fillWidth: true
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                implicitHeight: checksColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                ColumnLayout {
                    id: checksColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Kirigami.Units.smallSpacing * 2
                    anchors.rightMargin: Kirigami.Units.smallSpacing * 2
                    spacing: Kirigami.Units.smallSpacing

                    QQC2.CheckBox {
                        id: gameCheck
                        objectName: "settingsVerifyGameCheck"
                        text: "验证游戏完整性"
                        checked: root.effectiveVerifyGame
                        enabled: !root.missing && !root.useGlobal
                        onToggled: root.saveValues({ "verifyGame": checked })
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        Layout.leftMargin: Kirigami.Units.gridUnit * 2.5
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "启动前核对游戏实例所需的游戏文件是否齐全，并在有校验信息时核对文件内容。"
                    }
                    QQC2.CheckBox {
                        id: javaCheck
                        objectName: "settingsVerifyJavaCheck"
                        text: "Java 兼容性"
                        checked: root.effectiveVerifyJava
                        enabled: !root.missing && !root.useGlobal
                        onToggled: root.saveValues({ "verifyJava": checked })
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        Layout.leftMargin: Kirigami.Units.gridUnit * 2.5
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "启动前核对所选 Java 运行时的版本与运行架构是否符合游戏实例的要求。"
                    }
                }
            }

            // ---- Java 指派 ----
            Rectangle {
                Layout.fillWidth: true
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                implicitHeight: javaColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                ColumnLayout {
                    id: javaColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Kirigami.Units.smallSpacing * 2
                    anchors.rightMargin: Kirigami.Units.smallSpacing * 2
                    spacing: Kirigami.Units.smallSpacing

                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 3
                        text: "Java 指派"
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "默认跟随启动前检查的结果；也可以只为这个实例指定 Java 可执行文件。指定只影响本实例，其他实例与系统默认 Java 保持不变。"
                    }
                    QQC2.Label {
                        objectName: "settingsJavaText"
                        Layout.fillWidth: true
                        wrapMode: Text.WrapAnywhere
                        color: Kirigami.Theme.textColor
                        text: root.javaSummary
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "settingsChooseJavaButton"
                            text: "选择 Java…"
                            icon.name: "document-open"
                            enabled: !root.missing
                            onClicked: javaDialog.open()
                        }
                        QQC2.Button {
                            objectName: "settingsClearJavaButton"
                            text: "跟随启动检查"
                            icon.name: "edit-undo"
                            enabled: !root.missing && root.javaChoice.length > 0
                            onClicked: root.saveValues({ "javaChoice": "" })
                        }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: "指定的 Java 缺失或不再兼容时，启动前会说明原因并允许改选；不会影响共享的游戏版本文件。"
                    }
                }
            }

            QQC2.Label {
                objectName: "settingsStatusLabel"
                Layout.fillWidth: true
                wrapMode: Text.WrapAnywhere
                font: Kirigami.Theme.smallFont
                color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
                visible: root.errorText.length > 0 || root.notice.length > 0
                text: root.errorText.length > 0 ? root.errorText : root.notice
            }
        }
    }

    FileDialog {
        id: javaDialog
        title: "选择 Java 可执行文件"
        fileMode: FileDialog.OpenFile
        nameFilters: ["Java 可执行文件 (*)", "所有文件 (*)"]
        onAccepted: {
            var path = ""
            if (root.files && typeof root.files.localPath === "function")
                path = root.files.localPath(selectedFile)
            if (path.length === 0 && selectedFile)
                path = decodeURIComponent(String(selectedFile).replace(/^file:\/\//, ""))
            root.chooseJavaPath(path)
        }
    }
}
