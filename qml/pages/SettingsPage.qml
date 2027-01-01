pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

// 设置页（工单 06）：界面语言、外观、下载源、代理、下载档位与限速、窗口行为、关闭时确认、
// Java 路径、低占用模式与重新运行首次运行引导。每项改动立即由 SettingsController
// 写入各自的持久化文件；页面只绑定属性与调用 Q_INVOKABLE，不保存业务状态。
Kirigami.ScrollablePage {
    id: root
    objectName: "page-settings"
    title: qsTrId("prefs.page.title")

    // 上下文属性 settings（SettingsController）；独立测试可注入假对象。
    property var ctrl: (typeof settings !== "undefined" ? settings : null)
    property var appController: (typeof app !== "undefined" ? app : null)

    function savedFor(section) {
        return root.ctrl !== null && root.ctrl.lastSection === section
               && root.ctrl.statusText !== "" && root.ctrl.errorText === ""
    }

    function localPath(url) {
        var text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    function intOrZero(text) {
        var value = parseInt(String(text), 10)
        return isNaN(value) ? 0 : value
    }

    // 语言：优先使用注入的 i18n 上下文（即时切换、系统语言默认与内置 en_US）；
    // 旧 QML 测试没有 i18n 上下文时安全回退到 settings 控制器与内置简中；
    // 两者都缺失时仍保留内置简中默认项，不因上下文缺失抛错。
    function i18nContext() {
        return (typeof i18n !== "undefined" && i18n !== null) ? i18n : null
    }

    function languageCodes() {
        var codes = []
        var list = null
        var ctx = root.i18nContext()
        if (ctx && ctx.availableLanguages !== undefined && ctx.availableLanguages !== null)
            list = ctx.availableLanguages
        else if (root.ctrl && root.ctrl.availableLanguages !== undefined && root.ctrl.availableLanguages !== null)
            list = root.ctrl.availableLanguages
        if (list !== null) {
            for (var i = 0; i < list.length; ++i) {
                var code = String(list[i])
                if (code !== "" && codes.indexOf(code) < 0)
                    codes.push(code)
            }
        }
        if (codes.indexOf("zh_CN") < 0)
            codes.unshift("zh_CN")
        return codes
    }

    function currentLanguage() {
        if (root.ctrl && typeof root.ctrl.currentLanguage === "string" && root.ctrl.currentLanguage !== "")
            return root.ctrl.currentLanguage
        if (root.ctrl && typeof root.ctrl.selectedLanguage === "string" && root.ctrl.selectedLanguage !== "")
            return root.ctrl.selectedLanguage
        var ctx = root.i18nContext()
        if (ctx && typeof ctx.currentLanguage === "string" && ctx.currentLanguage !== "")
            return ctx.currentLanguage
        return "zh_CN"
    }

    function languageLabel(code) {
        var ctx = root.i18nContext()
        if (ctx && typeof ctx.languageName === "function") {
            // 读取当前语言，让显示名绑定在切换语言后重新求值。
            if (typeof ctx.language === "string")
                return ctx.languageName(code)
        }
        if (code === "zh_CN")
            return qsTrId("prefs.language.name.zh_CN")
        if (code === "en_US")
            return qsTrId("prefs.language.name.en_US")
        return String(code)
    }

    function languageDirectoryPath() {
        var ctx = root.i18nContext()
        if (ctx && typeof ctx.languageDirectory === "string" && ctx.languageDirectory !== "")
            return ctx.languageDirectory
        if (root.ctrl && typeof root.ctrl.languageDirectory === "string")
            return root.ctrl.languageDirectory
        return ""
    }

    function chooseLanguage(code) {
        // 控制器在应用内会保存并热切换（并记录已保存反馈）；没有控制器时直接用 i18n 热切换。
        if (root.ctrl && typeof root.ctrl.selectLanguage === "function") {
            root.ctrl.selectLanguage(code)
            return
        }
        var ctx = root.i18nContext()
        if (ctx && typeof ctx.setLanguage === "function")
            ctx.setLanguage(code)
    }

    function rescanLanguages() {
        if (root.ctrl && typeof root.ctrl.rescanLanguages === "function") {
            root.ctrl.rescanLanguages()
            return
        }
        var ctx = root.i18nContext()
        if (ctx && typeof ctx.rescanLanguages === "function")
            ctx.rescanLanguages()
    }

    function openLanguageDirectory() {
        if (root.ctrl && typeof root.ctrl.openLanguageDirectory === "function")
            root.ctrl.openLanguageDirectory()
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: Kirigami.Units.largeSpacing

        // 统一反馈：成功/错误都来自控制器；错误优先且用负向色。
        QQC2.Label {
            objectName: "settingsFeedbackLabel"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: root.ctrl !== null
                     && (root.ctrl.statusText !== "" || root.ctrl.errorText !== "")
            color: root.ctrl && root.ctrl.errorText !== ""
                   ? Kirigami.Theme.negativeTextColor
                   : Kirigami.Theme.positiveTextColor
            text: root.ctrl
                  ? (root.ctrl.errorText !== "" ? root.ctrl.errorText : root.ctrl.statusText)
                  : ""
        }

        // ---- 外观 ----
        Kirigami.AbstractCard {
            objectName: "appearanceCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.appearance.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "appearanceSavedLabel"
                        visible: root.savedFor("appearance")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.appearance.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "appearanceSystemRadio"
                        text: qsTrId("prefs.appearance.system")
                        checked: root.ctrl ? root.ctrl.appearance === "system" : false
                        onClicked: if (root.ctrl) root.ctrl.appearance = "system"
                    }
                    QQC2.RadioButton {
                        objectName: "appearanceDarkRadio"
                        text: qsTrId("prefs.appearance.dark")
                        checked: root.ctrl ? root.ctrl.appearance === "dark" : false
                        onClicked: if (root.ctrl) root.ctrl.appearance = "dark"
                    }
                    QQC2.RadioButton {
                        objectName: "appearanceLightRadio"
                        text: qsTrId("prefs.appearance.light")
                        checked: root.ctrl ? root.ctrl.appearance === "light" : false
                        onClicked: if (root.ctrl) root.ctrl.appearance = "light"
                    }
                    Item { Layout.fillWidth: true }
                }
                QQC2.Label {
                    objectName: "appearanceSchemeLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl
                          ? (root.ctrl.darkScheme
                             ? qsTrId("prefs.appearance.kdeScheme.dark").arg(root.ctrl.colorSchemeName)
                             : qsTrId("prefs.appearance.kdeScheme.light").arg(root.ctrl.colorSchemeName))
                          : qsTrId("prefs.appearance.kdeScheme.unknown")
                }
            }
        }

        // ---- 语言 ----
        Kirigami.AbstractCard {
            objectName: "languageCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.language.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "languageSavedLabel"
                        visible: root.savedFor("language")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.language.intro")
                }
                QQC2.Label {
                    objectName: "languageCurrentLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: qsTrId("prefs.language.current").arg(root.languageLabel(root.currentLanguage()))
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Repeater {
                        model: root.languageCodes()
                        delegate: QQC2.RadioButton {
                            required property var modelData
                            objectName: "languageRadio-" + modelData
                            text: root.languageLabel(modelData)
                            checked: root.currentLanguage() === modelData
                            enabled: root.ctrl !== null && typeof root.ctrl.selectLanguage === "function"
                            onClicked: root.chooseLanguage(modelData)
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "rescanLanguagesButton"
                        text: qsTrId("prefs.language.rescan")
                        enabled: root.ctrl !== null && typeof root.ctrl.rescanLanguages === "function"
                        onClicked: root.rescanLanguages()
                    }
                    QQC2.Button {
                        objectName: "openLanguageDirectoryButton"
                        text: qsTrId("prefs.language.open")
                        enabled: root.ctrl !== null && typeof root.ctrl.openLanguageDirectory === "function"
                        onClicked: root.openLanguageDirectory()
                    }
                    Item { Layout.fillWidth: true }
                }
                QQC2.Label {
                    objectName: "languageDirectoryLabel"
                    visible: root.ctrl !== null && root.languageDirectoryPath() !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    color: Kirigami.Theme.textColor
                    text: qsTrId("prefs.language.directory").arg(root.languageDirectoryPath())
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.language.hint")
                }
            }
        }

        // ---- 下载源 ----
        Kirigami.AbstractCard {
            objectName: "sourceCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.source.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "sourceSavedLabel"
                        visible: root.savedFor("source")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.source.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "sourceAutoRadio"
                        text: qsTrId("prefs.source.mode.auto")
                        checked: root.ctrl ? root.ctrl.downloadSourceMode === 0 : false
                        onClicked: if (root.ctrl) root.ctrl.downloadSourceMode = 0
                    }
                    QQC2.RadioButton {
                        objectName: "sourceOfficialRadio"
                        text: qsTrId("prefs.source.mode.official")
                        checked: root.ctrl ? root.ctrl.downloadSourceMode === 1 : false
                        onClicked: if (root.ctrl) root.ctrl.downloadSourceMode = 1
                    }
                    QQC2.RadioButton {
                        objectName: "sourceBmclRadio"
                        text: qsTrId("prefs.source.mode.bmcl")
                        checked: root.ctrl ? root.ctrl.downloadSourceMode === 2 : false
                        onClicked: if (root.ctrl) root.ctrl.downloadSourceMode = 2
                    }
                    Item { Layout.fillWidth: true }
                }
                QQC2.Label {
                    objectName: "sourceModeLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? qsTrId("prefs.source.current").arg(root.ctrl.sourceModeName) : ""
                }
                QQC2.Label {
                    objectName: "sourcePreferredLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? qsTrId("prefs.source.preferred").arg(root.ctrl.sourcePreferredName) : ""
                }
                QQC2.Label {
                    objectName: "sourceDescriptionLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? root.ctrl.sourceDescription : ""
                }
            }
        }

        // ---- 代理 ----
        Kirigami.AbstractCard {
            objectName: "proxyCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.proxy.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "proxySavedLabel"
                        visible: root.savedFor("proxy")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.proxy.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "proxySystemRadio"
                        text: qsTrId("prefs.proxy.mode.system")
                        checked: root.ctrl ? root.ctrl.proxyMode === 0 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 0
                    }
                    QQC2.RadioButton {
                        objectName: "proxyDirectRadio"
                        text: qsTrId("prefs.proxy.mode.direct")
                        checked: root.ctrl ? root.ctrl.proxyMode === 1 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 1
                    }
                    QQC2.RadioButton {
                        objectName: "proxyHttpRadio"
                        text: qsTrId("prefs.proxy.mode.http")
                        checked: root.ctrl ? root.ctrl.proxyMode === 2 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 2
                    }
                    QQC2.RadioButton {
                        objectName: "proxySocksRadio"
                        text: qsTrId("prefs.proxy.mode.socks5")
                        checked: root.ctrl ? root.ctrl.proxyMode === 3 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 3
                    }
                    Item { Layout.fillWidth: true }
                }
                QQC2.Label {
                    objectName: "proxyDescriptionLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? qsTrId("prefs.proxy.current").arg(root.ctrl.proxyDescription) : ""
                }
                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    columnSpacing: Kirigami.Units.largeSpacing
                    rowSpacing: Kirigami.Units.smallSpacing

                    QQC2.Label {
                        text: qsTrId("prefs.proxy.host")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyHostField
                        objectName: "proxyHostField"
                        Layout.fillWidth: true
                        placeholderText: qsTrId("prefs.proxy.host.placeholder")
                        text: root.ctrl ? root.ctrl.proxyHost : ""
                    }
                    QQC2.Label {
                        text: qsTrId("prefs.proxy.port")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyPortField
                        objectName: "proxyPortField"
                        Layout.fillWidth: true
                        placeholderText: "1–65535"
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 0; top: 65535 }
                        text: root.ctrl && root.ctrl.proxyPort > 0 ? String(root.ctrl.proxyPort) : ""
                    }
                    QQC2.Label {
                        text: qsTrId("prefs.proxy.user")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyUserField
                        objectName: "proxyUserField"
                        Layout.fillWidth: true
                        placeholderText: qsTrId("prefs.proxy.credential.placeholder")
                        text: root.ctrl ? root.ctrl.proxyUser : ""
                    }
                    QQC2.Label {
                        text: qsTrId("prefs.proxy.secret")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyPasswordField
                        objectName: "proxyPasswordField"
                        Layout.fillWidth: true
                        echoMode: TextInput.Password
                        placeholderText: root.ctrl && root.ctrl.hasSavedProxyCredentials
                                         ? qsTrId("prefs.proxy.secret.placeholder.saved")
                                         : qsTrId("prefs.proxy.credential.placeholder")
                        text: ""
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.CheckBox {
                        id: clearPasswordCheck
                        objectName: "clearProxyPasswordCheck"
                        visible: root.ctrl !== null && root.ctrl.hasSavedProxyCredentials
                        text: qsTrId("prefs.proxy.clearPassword")
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Button {
                        objectName: "saveProxyButton"
                        text: qsTrId("prefs.proxy.save")
                        highlighted: true
                        enabled: root.ctrl !== null
                        onClicked: {
                            if (!root.ctrl) return
                            var ok = root.ctrl.saveProxy(root.ctrl.proxyMode, proxyHostField.text,
                                                         root.intOrZero(proxyPortField.text),
                                                         proxyUserField.text, proxyPasswordField.text,
                                                         clearPasswordCheck.checked)
                            if (ok) {
                                proxyPasswordField.text = ""
                                clearPasswordCheck.checked = false
                            }
                        }
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.proxy.hint")
                }
            }
        }

        // ---- 下载档位与限速 ----
        Kirigami.AbstractCard {
            objectName: "downloadCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.download.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "downloadSavedLabel"
                        visible: root.savedFor("download")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.download.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "profileBalancedRadio"
                        text: qsTrId("prefs.download.profile.balanced")
                        checked: root.ctrl ? root.ctrl.downloadProfile === "balanced" : false
                        onClicked: if (root.ctrl) root.ctrl.downloadProfile = "balanced"
                    }
                    QQC2.RadioButton {
                        objectName: "profileLowFootprintRadio"
                        text: qsTrId("prefs.download.profile.lowFootprint")
                        checked: root.ctrl ? root.ctrl.downloadProfile === "low-footprint" : false
                        onClicked: if (root.ctrl) root.ctrl.downloadProfile = "low-footprint"
                    }
                    QQC2.RadioButton {
                        objectName: "profileFastRadio"
                        text: qsTrId("prefs.download.profile.fast")
                        checked: root.ctrl ? root.ctrl.downloadProfile === "fast" : false
                        onClicked: if (root.ctrl) root.ctrl.downloadProfile = "fast"
                    }
                    Item { Layout.fillWidth: true }
                }
                QQC2.Label {
                    objectName: "downloadProfileLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? qsTrId("prefs.download.profile.current").arg(root.ctrl.downloadProfileName) : ""
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.download.profileDetails")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        text: qsTrId("prefs.download.rateLimit")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: rateLimitField
                        objectName: "rateLimitField"
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 8
                        placeholderText: qsTrId("prefs.download.rateLimit.placeholder")
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 0; top: 1048576 }
                        text: root.ctrl ? String(root.ctrl.rateLimitKBps) : "0"
                    }
                    QQC2.Label {
                        text: qsTrId("prefs.download.rateLimit.unit")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Button {
                        objectName: "saveRateLimitButton"
                        text: qsTrId("prefs.download.rateLimit.save")
                        enabled: root.ctrl !== null
                        onClicked: {
                            if (root.ctrl) root.ctrl.rateLimitKBps = root.intOrZero(rateLimitField.text)
                        }
                    }
                }
            }
        }

        // ---- 窗口行为与关闭确认 ----
        Kirigami.AbstractCard {
            objectName: "windowCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.window.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "windowSavedLabel"
                        visible: root.savedFor("window")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.window.intro")
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.RadioButton {
                        objectName: "windowKeepRadio"
                        text: qsTrId("prefs.window.preference.keepDefault")
                        checked: root.ctrl ? root.ctrl.windowPreference === 0 : false
                        onClicked: if (root.ctrl) root.ctrl.windowPreference = 0
                    }
                    QQC2.RadioButton {
                        objectName: "windowHideRadio"
                        text: qsTrId("prefs.window.preference.hide")
                        checked: root.ctrl ? root.ctrl.windowPreference === 1 : false
                        onClicked: if (root.ctrl) root.ctrl.windowPreference = 1
                    }
                    QQC2.RadioButton {
                        objectName: "windowQuitRadio"
                        text: qsTrId("prefs.window.preference.quit")
                        checked: root.ctrl ? root.ctrl.windowPreference === 2 : false
                        onClicked: if (root.ctrl) root.ctrl.windowPreference = 2
                    }
                }
                QQC2.Label {
                    objectName: "windowPreferenceLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? qsTrId("prefs.window.current").arg(root.ctrl.windowPreferenceName) : ""
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.window.preferenceDetails")
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: 1
                    color: Kirigami.Theme.disabledTextColor
                    opacity: 0.4
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.CheckBox {
                        objectName: "confirmOnCloseCheck"
                        text: qsTrId("prefs.window.confirmOnClose")
                        checked: root.ctrl ? root.ctrl.confirmOnClose : true
                        onClicked: if (root.ctrl) root.ctrl.confirmOnClose = checked
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "confirmSavedLabel"
                        visible: root.savedFor("confirm")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.window.confirmIntro")
                }
            }
        }

        // ---- Java 路径 ----
        Kirigami.AbstractCard {
            objectName: "javaCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.java.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "javaSavedLabel"
                        visible: root.savedFor("java")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.java.intro")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: javaPathField
                        objectName: "javaPathField"
                        Layout.fillWidth: true
                        placeholderText: qsTrId("prefs.java.path.placeholder")
                        text: root.ctrl ? root.ctrl.javaPath : ""
                        onAccepted: if (root.ctrl) root.ctrl.saveJavaPath(text)
                    }
                    QQC2.Button {
                        objectName: "chooseJavaButton"
                        text: qsTrId("prefs.java.chooseFile")
                        onClicked: javaFileDialog.open()
                    }
                    QQC2.Button {
                        objectName: "saveJavaButton"
                        text: qsTrId("prefs.java.save")
                        highlighted: true
                        enabled: root.ctrl !== null
                        onClicked: if (root.ctrl) root.ctrl.saveJavaPath(javaPathField.text)
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.CheckBox {
                        objectName: "autoDetectJavaCheck"
                        text: qsTrId("prefs.java.autoDetect")
                        checked: root.ctrl ? root.ctrl.autoDetectJava : true
                        onClicked: if (root.ctrl) root.ctrl.autoDetectJava = checked
                    }
                    QQC2.CheckBox {
                        objectName: "autoDownloadJavaCheck"
                        text: qsTrId("prefs.java.autoDownload")
                        checked: root.ctrl ? root.ctrl.autoDownloadJava : true
                        onClicked: if (root.ctrl) root.ctrl.autoDownloadJava = checked
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }

        // ---- 低占用模式 ----
        Kirigami.AbstractCard {
            objectName: "renderCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.render.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "renderSavedLabel"
                        visible: root.savedFor("render")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.CheckBox {
                    objectName: "lowFootprintCheck"
                    text: qsTrId("prefs.render.checkbox")
                    checked: root.ctrl ? root.ctrl.lowFootprintRender : true
                    onClicked: if (root.ctrl) root.ctrl.lowFootprintRender = checked
                }
                QQC2.Label {
                    objectName: "lowFootprintStateLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl
                          ? (root.ctrl.lowFootprintRender
                             ? qsTrId("prefs.render.state.on")
                             : qsTrId("prefs.render.state.off"))
                          : ""
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.render.intro")
                }
            }
        }

        // ---- 启动前检查（全局默认） ----
        Kirigami.AbstractCard {
            objectName: "checksCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    Kirigami.Heading {
                        level: 2
                        text: qsTrId("prefs.checks.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "checksSavedLabel"
                        visible: root.savedFor("checks")
                        text: qsTrId("prefs.common.saved")
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.CheckBox {
                    objectName: "verifyGameCheck"
                    text: qsTrId("prefs.checks.verifyGame")
                    checked: root.ctrl ? root.ctrl.verifyGame : true
                    onClicked: if (root.ctrl) root.ctrl.verifyGame = checked
                }
                QQC2.CheckBox {
                    objectName: "verifyJavaCheck"
                    text: qsTrId("prefs.checks.verifyJava")
                    checked: root.ctrl ? root.ctrl.verifyJava : true
                    onClicked: if (root.ctrl) root.ctrl.verifyJava = checked
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.checks.intro")
                }
            }
        }

        // ---- 首次运行引导 ----
        Kirigami.AbstractCard {
            objectName: "onboardingCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 2
                    text: qsTrId("prefs.onboarding.title")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.onboarding.intro")
                }
                QQC2.Button {
                    objectName: "reopenOnboardingButton"
                    text: qsTrId("prefs.onboarding.reopen")
                    enabled: root.ctrl !== null
                    onClicked: if (root.ctrl) root.ctrl.reopenOnboarding()
                }
            }
        }

        // ---- 关于 ----
        Kirigami.AbstractCard {
            objectName: "aboutCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 2
                    text: qsTrId("prefs.about.title")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: qsTrId("prefs.about.product")
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("prefs.about.storage")
                }
            }
        }
    }

    FileDialog {
        id: javaFileDialog
        objectName: "javaFileDialog"
        title: qsTrId("prefs.java.dialog.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("prefs.java.dialog.javaFilter"), qsTrId("prefs.java.dialog.allFiles")]
        onAccepted: {
            javaPathField.text = root.localPath(selectedFile)
        }
    }

    Component.onCompleted: {
        // 页面打开时重新读取持久化设置（引导或其他页面可能刚写入 setup.json）。
        if (root.ctrl && typeof root.ctrl.refresh === "function")
            root.ctrl.refresh()
    }
}