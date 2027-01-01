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
import "../Format.js" as Format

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
    property var noticeSpec: null
    property string noticeRaw: ""
    readonly property string notice: root.noticeRaw.length > 0 ? root.noticeRaw : (root.noticeSpec ? root.noticeSpec() : "")
    property var errorSpec: null
    property string errorRaw: ""
    readonly property string errorText: root.errorRaw.length > 0 ? root.errorRaw : (root.errorSpec ? root.errorSpec() : "")

    function setNotice(spec, raw) { root.noticeSpec = spec || null; root.noticeRaw = raw || "" }
    function setError(spec, raw) { root.errorSpec = spec || null; root.errorRaw = raw || "" }

    // 与 checksettings.h 的 effectiveChecks 一致：跟随全局时用全局值；关闭后按实例本地值执行，
    // 本地值可以反向覆盖全局（关闭全局的验证时，可只为这个实例打开）。
    readonly property bool effectiveVerifyGame: root.useGlobal ? root.globalVerifyGame : root.verifyGame
    readonly property bool effectiveVerifyJava: root.useGlobal ? root.globalVerifyJava : root.verifyJava
    readonly property bool missing: !root.controller || typeof root.controller.instanceDetails !== "function"
    // 当前界面语言：语言热切换后重读详情里按语言生成的只读文本（如 Java 说明）；
    // 只重读控制器详情，不清开关状态、错误/提示或备注草稿。
    readonly property string i18nLanguage: (typeof i18n !== "undefined" && i18n !== null) ? String(i18n.language || "") : ""
    onI18nLanguageChanged: root.sync()

    readonly property string globalHint: {
        if (!root.checkController)
            return qsTrId("files.settings.globalHint.unavailable")
        return Format.formatArgs(qsTrId("files.settings.globalHint.template"), [
            root.globalVerifyGame ? qsTrId("files.settings.toggle.on") : qsTrId("files.settings.toggle.off"),
            root.globalVerifyJava ? qsTrId("files.settings.toggle.on") : qsTrId("files.settings.toggle.off")
        ])
    }
    readonly property string javaSummary: {
        if (root.javaChoice.length > 0) {
            if (root.javaText.length > 0 && root.javaText !== root.javaChoice)
                return Format.formatArgs(qsTrId("files.settings.javaSummary.assignedWithName"), [root.javaChoice, root.javaText])
            return qsTrId("files.settings.javaSummary.assigned").arg(root.javaChoice)
        }
        if (root.javaText.length > 0)
            return qsTrId("files.settings.javaSummary.followWithName").arg(root.javaText)
        return qsTrId("files.settings.javaSummary.follow")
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
            root.setError(function() { return qsTrId("files.settings.error.unsupported") })
            root.setNotice(null)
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
        root.setError(null)
        root.setNotice(null)
        if (root.controller.updateInstance(root.instanceId, values)) {
            root.setNotice(function() { return qsTrId("files.settings.notice.saved") })
            root.sync()
            return true
        }
        var failure = root.controllerError("")
        root.setError(failure.length > 0 ? null : function() { return qsTrId("files.settings.error.save") }, failure)
        root.setNotice(null)
        root.applyLocal(previous)
        root.sync()
        return false
    }

    function chooseJavaPath(path) {
        if (!path || path.length === 0) {
            root.setError(function() { return qsTrId("files.settings.error.javaNotChosen") })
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
                text: qsTrId("files.settings.heading")
            }

            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                font: Kirigami.Theme.smallFont
                color: Kirigami.Theme.neutralTextColor
                text: qsTrId("files.settings.intro")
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
                        text: qsTrId("files.settings.useGlobal")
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
                        text: qsTrId("files.settings.localHint")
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
                        text: qsTrId("files.settings.verifyGame")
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
                        text: qsTrId("files.settings.verifyGame.desc")
                    }
                    QQC2.CheckBox {
                        id: javaCheck
                        objectName: "settingsVerifyJavaCheck"
                        text: qsTrId("files.settings.verifyJava")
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
                        text: qsTrId("files.settings.verifyJava.desc")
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
                        text: qsTrId("files.settings.java.title")
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        font: Kirigami.Theme.smallFont
                        color: Kirigami.Theme.neutralTextColor
                        text: qsTrId("files.settings.java.intro")
                    }
                    QQC2.Label {
                        objectName: "settingsJavaText"
                        Layout.fillWidth: true
                        wrapMode: Text.WrapAnywhere
                        color: Kirigami.Theme.textColor
                        textFormat: Text.PlainText
                        text: root.javaSummary
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "settingsChooseJavaButton"
                            text: qsTrId("files.settings.java.choose")
                            icon.name: "document-open"
                            enabled: !root.missing
                            onClicked: javaDialog.open()
                        }
                        QQC2.Button {
                            objectName: "settingsClearJavaButton"
                            text: qsTrId("files.settings.java.follow")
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
                        text: qsTrId("files.settings.java.hint")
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
                textFormat: Text.PlainText
                text: root.errorText.length > 0 ? root.errorText : root.notice
            }
        }
    }

    FileDialog {
        id: javaDialog
        title: qsTrId("files.settings.java.dialog.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("files.settings.java.dialog.filter.java"), qsTrId("files.settings.java.dialog.filter.all")]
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