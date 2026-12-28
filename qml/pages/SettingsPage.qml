pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

// 设置页（工单 06）：外观、下载源、代理、下载档位与限速、窗口行为、关闭时确认、
// Java 路径、低占用模式与重新运行首次运行引导。每项改动立即由 SettingsController
// 写入各自的持久化文件；页面只绑定属性与调用 Q_INVOKABLE，不保存业务状态。
Kirigami.ScrollablePage {
    id: root
    objectName: "page-settings"
    title: "设置"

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
                        text: "外观"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "appearanceSavedLabel"
                        visible: root.savedFor("appearance")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "选择后立即生效并写入 setup.json；跟随系统时使用 KDE 桌面当前配色。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "appearanceSystemRadio"
                        text: "跟随系统"
                        checked: root.ctrl ? root.ctrl.appearance === "system" : false
                        onClicked: if (root.ctrl) root.ctrl.appearance = "system"
                    }
                    QQC2.RadioButton {
                        objectName: "appearanceDarkRadio"
                        text: "深色"
                        checked: root.ctrl ? root.ctrl.appearance === "dark" : false
                        onClicked: if (root.ctrl) root.ctrl.appearance = "dark"
                    }
                    QQC2.RadioButton {
                        objectName: "appearanceLightRadio"
                        text: "浅色"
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
                          ? "当前 KDE 配色：" + root.ctrl.colorSchemeName
                            + (root.ctrl.darkScheme ? "（深色）" : "（浅色）")
                          : "当前 KDE 配色：未知"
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
                        text: "下载源"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "sourceSavedLabel"
                        visible: root.savedFor("source")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "下载源选择写入 source.json，并立即用于版本下载、游戏文件与模组前置库查询。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "sourceAutoRadio"
                        text: "自动"
                        checked: root.ctrl ? root.ctrl.downloadSourceMode === 0 : false
                        onClicked: if (root.ctrl) root.ctrl.downloadSourceMode = 0
                    }
                    QQC2.RadioButton {
                        objectName: "sourceOfficialRadio"
                        text: "仅官方源"
                        checked: root.ctrl ? root.ctrl.downloadSourceMode === 1 : false
                        onClicked: if (root.ctrl) root.ctrl.downloadSourceMode = 1
                    }
                    QQC2.RadioButton {
                        objectName: "sourceBmclRadio"
                        text: "仅 BMCLAPI"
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
                    text: root.ctrl ? "当前：" + root.ctrl.sourceModeName : ""
                }
                QQC2.Label {
                    objectName: "sourcePreferredLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: root.ctrl ? "当前首选来源：" + root.ctrl.sourcePreferredName : ""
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
                        text: "代理"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "proxySavedLabel"
                        visible: root.savedFor("proxy")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "选择「跟随系统」时读取 KDE 系统代理；也可以直连或指定 HTTP / SOCKS5 代理。"
                          + "密码只保存在本机 proxy.json，不回显、不写入日志或诊断；留空表示保持已保存的密码。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "proxySystemRadio"
                        text: "跟随系统"
                        checked: root.ctrl ? root.ctrl.proxyMode === 0 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 0
                    }
                    QQC2.RadioButton {
                        objectName: "proxyDirectRadio"
                        text: "直连"
                        checked: root.ctrl ? root.ctrl.proxyMode === 1 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 1
                    }
                    QQC2.RadioButton {
                        objectName: "proxyHttpRadio"
                        text: "HTTP 代理"
                        checked: root.ctrl ? root.ctrl.proxyMode === 2 : false
                        onClicked: if (root.ctrl) root.ctrl.proxyMode = 2
                    }
                    QQC2.RadioButton {
                        objectName: "proxySocksRadio"
                        text: "SOCKS5 代理"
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
                    text: root.ctrl ? "当前：" + root.ctrl.proxyDescription : ""
                }
                GridLayout {
                    Layout.fillWidth: true
                    columns: 2
                    columnSpacing: Kirigami.Units.largeSpacing
                    rowSpacing: Kirigami.Units.smallSpacing

                    QQC2.Label {
                        text: "主机"
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyHostField
                        objectName: "proxyHostField"
                        Layout.fillWidth: true
                        placeholderText: "例如 127.0.0.1"
                        text: root.ctrl ? root.ctrl.proxyHost : ""
                    }
                    QQC2.Label {
                        text: "端口"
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
                        text: "用户名"
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyUserField
                        objectName: "proxyUserField"
                        Layout.fillWidth: true
                        placeholderText: "可选（需要认证时填写）"
                        text: root.ctrl ? root.ctrl.proxyUser : ""
                    }
                    QQC2.Label {
                        text: "密码"
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: proxyPasswordField
                        objectName: "proxyPasswordField"
                        Layout.fillWidth: true
                        echoMode: TextInput.Password
                        placeholderText: root.ctrl && root.ctrl.hasSavedProxyCredentials
                                         ? "已保存密码（留空保持不变）" : "可选（需要认证时填写）"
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
                        text: "清除已保存的密码"
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Button {
                        objectName: "saveProxyButton"
                        text: "保存代理设置"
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
                    text: "HTTP / SOCKS5 代理需要填写主机与 1–65535 的端口；切换模式会立即保存，地址与认证在点击「保存代理设置」后生效。"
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
                        text: "下载档位与限速"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "downloadSavedLabel"
                        visible: root.savedFor("download")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "档位与限速保存在 download.json，在下次安装/下载时生效；默认平衡档、不限速。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.largeSpacing
                    QQC2.RadioButton {
                        objectName: "profileBalancedRadio"
                        text: "平衡"
                        checked: root.ctrl ? root.ctrl.downloadProfile === "balanced" : false
                        onClicked: if (root.ctrl) root.ctrl.downloadProfile = "balanced"
                    }
                    QQC2.RadioButton {
                        objectName: "profileLowFootprintRadio"
                        text: "低占用"
                        checked: root.ctrl ? root.ctrl.downloadProfile === "low-footprint" : false
                        onClicked: if (root.ctrl) root.ctrl.downloadProfile = "low-footprint"
                    }
                    QQC2.RadioButton {
                        objectName: "profileFastRadio"
                        text: "高速"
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
                    text: root.ctrl ? "当前档位：" + root.ctrl.downloadProfileName : ""
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "平衡：文件 10 路并发、分块 4 路（默认）；低占用：文件 4 路并发、分块 2 路；高速：文件 16 路并发、分块 8 路。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        text: "限速"
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: rateLimitField
                        objectName: "rateLimitField"
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 8
                        placeholderText: "0 = 不限速"
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 0; top: 1048576 }
                        text: root.ctrl ? String(root.ctrl.rateLimitKBps) : "0"
                    }
                    QQC2.Label {
                        text: "KB/s（0 表示不限速；按单连接限速）"
                        color: Kirigami.Theme.neutralTextColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Button {
                        objectName: "saveRateLimitButton"
                        text: "保存限速"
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
                        text: "窗口行为与关闭确认"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "windowSavedLabel"
                        visible: root.savedFor("window")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "窗口行为保存在 window.json：启动成功且游戏开始运行后才生效；启动失败时窗口保持可用。"
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.RadioButton {
                        objectName: "windowKeepRadio"
                        text: "保持原样（默认）"
                        checked: root.ctrl ? root.ctrl.windowPreference === 0 : false
                        onClicked: if (root.ctrl) root.ctrl.windowPreference = 0
                    }
                    QQC2.RadioButton {
                        objectName: "windowHideRadio"
                        text: "隐藏后恢复"
                        checked: root.ctrl ? root.ctrl.windowPreference === 1 : false
                        onClicked: if (root.ctrl) root.ctrl.windowPreference = 1
                    }
                    QQC2.RadioButton {
                        objectName: "windowQuitRadio"
                        text: "完全退出"
                        checked: root.ctrl ? root.ctrl.windowPreference === 2 : false
                        onClicked: if (root.ctrl) root.ctrl.windowPreference = 2
                    }
                }
                QQC2.Label {
                    objectName: "windowPreferenceLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl ? "当前：" + root.ctrl.windowPreferenceName : ""
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "保持原样：游戏运行期间启动器窗口保持显示；隐藏后恢复：游戏开始运行后隐藏窗口，游戏结束或崩溃后恢复；"
                          + "完全退出：游戏开始运行后启动器退出，游戏继续运行（不结束游戏进程）。"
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
                        text: "关闭时先弹出确认"
                        checked: root.ctrl ? root.ctrl.confirmOnClose : true
                        onClicked: if (root.ctrl) root.ctrl.confirmOnClose = checked
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "confirmSavedLabel"
                        visible: root.savedFor("confirm")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "每次点关闭都弹确认（默认开启）；有在途下载、登录或启动准备时，确认退出会取消它们并保留可续传的断点。"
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
                        text: "Java 路径"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "javaSavedLabel"
                        visible: root.savedFor("java")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "保存到 setup.json；从下次启动或重新检查起生效（不会改动正在运行的游戏），留空时自动检测系统 Java。"
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: javaPathField
                        objectName: "javaPathField"
                        Layout.fillWidth: true
                        placeholderText: "留空则自动检测系统 Java"
                        text: root.ctrl ? root.ctrl.javaPath : ""
                        onAccepted: if (root.ctrl) root.ctrl.saveJavaPath(text)
                    }
                    QQC2.Button {
                        objectName: "chooseJavaButton"
                        text: "选择文件…"
                        onClicked: javaFileDialog.open()
                    }
                    QQC2.Button {
                        objectName: "saveJavaButton"
                        text: "保存 Java 路径"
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
                        text: "自动检测 Java"
                        checked: root.ctrl ? root.ctrl.autoDetectJava : true
                        onClicked: if (root.ctrl) root.ctrl.autoDetectJava = checked
                    }
                    QQC2.CheckBox {
                        objectName: "autoDownloadJavaCheck"
                        text: "自动下载 Java 运行时"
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
                        text: "低占用模式"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "renderSavedLabel"
                        visible: root.savedFor("render")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.CheckBox {
                    objectName: "lowFootprintCheck"
                    text: "低占用模式（软件渲染）"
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
                             ? "当前状态：已开启（默认，软件渲染，重启后生效）"
                             : "当前状态：已关闭（硬件渲染，重启后生效）")
                          : ""
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "默认使用软件渲染以减少内存占用。如果滚动不够流畅，可以关闭此项使用硬件渲染。更改后请重启启动器。"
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
                        text: "启动前检查"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "checksSavedLabel"
                        visible: root.savedFor("checks")
                        text: "已保存"
                        color: Kirigami.Theme.positiveTextColor
                    }
                }
                QQC2.CheckBox {
                    objectName: "verifyGameCheck"
                    text: "验证游戏文件完整性（有校验信息时校验）"
                    checked: root.ctrl ? root.ctrl.verifyGame : true
                    onClicked: if (root.ctrl) root.ctrl.verifyGame = checked
                }
                QQC2.CheckBox {
                    objectName: "verifyJavaCheck"
                    text: "验证 Java 版本兼容性"
                    checked: root.ctrl ? root.ctrl.verifyJava : true
                    onClicked: if (root.ctrl) root.ctrl.verifyJava = checked
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "两项默认开启，切换后立即生效（写入 checks.json）。关闭后对应验证会被真实跳过，"
                          + "但仍保留最低启动条件：版本描述完整、文件存在可读、路径安全与 Java 可执行/架构核对。"
                          + "每个实例的「使用全局设置」是自己的总开关：跟随这里或使用实例记住的本地选择，"
                          + "切换时本地值保留。"
                          + "自动检测/自动下载 Java 是独立设置，不受这里影响。"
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
                    text: "首次运行引导"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "重新打开首次运行向导（Java → 外观 → 下载源与代理 → 微软登录 → 完成）；已有设置、实例与账号不会被删除。"
                }
                QQC2.Button {
                    objectName: "reopenOnboardingButton"
                    text: "重新运行首次运行引导"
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
                    text: "关于"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: "laoqijun-minecraft-launcher · 本地 Minecraft Java 版启动器（QML / Kirigami 界面）"
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "设置保存在应用数据目录；离线账号、凭据、下载源、代理、窗口行为与下载档位各自独立保存，互不覆盖。"
                }
            }
        }
    }

    FileDialog {
        id: javaFileDialog
        objectName: "javaFileDialog"
        title: "选择 Java 可执行文件"
        fileMode: FileDialog.OpenFile
        nameFilters: ["Java 可执行文件 (java java.exe)", "所有文件 (*)"]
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
