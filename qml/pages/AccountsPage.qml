pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

// 账号页（工单 06）：离线账号管理与微软登录（浏览器 / 设备码 / 取消 / 刷新 / 登出 / 多账号）。
// 只绑定 AccountsController 的公开属性与 Q_INVOKABLE；不显示、不复制任何令牌；
// 页面本身不保存业务状态，失败/成功提示都来自控制器（脱敏后）。
Kirigami.ScrollablePage {
    id: root
    objectName: "page-accounts"
    title: "账号"

    // 上下文属性 accounts（AccountsController）；独立测试可注入假对象。
    property var ctrl: (typeof accounts !== "undefined" ? accounts : null)
    property var appController: (typeof app !== "undefined" ? app : null)

    property string newOfflineName: ""
    property string renameOfflineName: ""
    property string pendingDeleteKey: ""
    property string pendingDeleteName: ""
    property string pendingSignOutKey: ""
    property string pendingSignOutName: ""

    function kindLabel(kind) {
        if (kind === "microsoft") return "微软账号"
        if (kind === "offline") return "离线账号"
        return "未选择账号"
    }

    function signInButtonText() {
        if (!root.ctrl) return "登录微软账号"
        return root.ctrl.signInPending ? "正在登录…" : "浏览器登录"
    }

    // 行内操作统一走页面函数：按钮只做委托，确认对话框与控制器调用集中在这里。
    function selectOffline(key) {
        if (root.ctrl) root.ctrl.selectAccount(key)
    }
    function requestDeleteOffline(key, name) {
        root.pendingDeleteKey = key
        root.pendingDeleteName = name
        deleteOfflineDialog.open()
    }
    function selectMicrosoft(key) {
        if (root.ctrl) root.ctrl.selectAccount(key)
    }
    function refreshMicrosoft(key) {
        if (root.ctrl) root.ctrl.refreshMicrosoftAccount(key)
    }
    function requestSignOutMicrosoft(key, name) {
        root.pendingSignOutKey = key
        root.pendingSignOutName = name
        signOutDialog.open()
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: Kirigami.Units.largeSpacing

        // ---- 当前身份摘要 ----
        Kirigami.AbstractCard {
            objectName: "currentIdentityCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: root.ctrl && root.ctrl.currentAccountKind === "microsoft"
                                ? "user-identity" : "system-users"
                        implicitWidth: Kirigami.Units.iconSizes.medium
                        implicitHeight: Kirigami.Units.iconSizes.medium
                        color: Kirigami.Theme.highlightColor
                    }
                    Kirigami.Heading {
                        level: 2
                        text: "当前玩家身份"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    Rectangle {
                        radius: Kirigami.Units.cornerRadius
                        color: Kirigami.Theme.highlightColor
                        implicitWidth: kindText.implicitWidth + Kirigami.Units.largeSpacing
                        implicitHeight: kindText.implicitHeight + Kirigami.Units.smallSpacing
                        QQC2.Label {
                            id: kindText
                            objectName: "accountKindLabel"
                            anchors.centerIn: parent
                            text: root.ctrl ? root.kindLabel(root.ctrl.currentAccountKind) : "未连接控制器"
                            color: Kirigami.Theme.highlightedTextColor
                            font.bold: true
                        }
                    }
                }

                QQC2.Label {
                    objectName: "accountNameLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    font.pointSize: Kirigami.Theme.defaultFont.pointSize + 4
                    font.bold: true
                    color: Kirigami.Theme.textColor
                    text: {
                        if (!root.ctrl) return "未连接账号控制器"
                        if (root.ctrl.currentAccountName !== "") return root.ctrl.currentAccountName
                        return "尚未选择账号"
                    }
                }

                QQC2.Label {
                    objectName: "identityStatusLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: {
                        if (!root.ctrl) return Kirigami.Theme.neutralTextColor
                        if (root.ctrl.currentAccountKind === "microsoft" && !root.ctrl.signedInMicrosoft)
                            return Kirigami.Theme.negativeTextColor
                        if (root.ctrl.signedInMicrosoft) return Kirigami.Theme.positiveTextColor
                        return Kirigami.Theme.neutralTextColor
                    }
                    text: {
                        if (!root.ctrl) return ""
                        if (root.ctrl.currentAccountKind === "microsoft") {
                            return root.ctrl.signedInMicrosoft
                                ? "微软在线身份有效（已由 Minecraft 官方服务确认）。"
                                : "该微软账号需要重新登录后才能启动游戏；登录失败或过期不会自动改用离线身份。"
                        }
                        if (root.ctrl.currentAccountKind === "offline")
                            return "离线身份只在本机使用；启动时以该玩家名进入游戏。"
                        return "还没有选择账号：新建离线账号或登录微软账号后即可启动。"
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: "security-high"
                        implicitWidth: Kirigami.Units.iconSizes.small
                        implicitHeight: Kirigami.Units.iconSizes.small
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.Label {
                        objectName: "credentialProtectionLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.ctrl
                              ? "凭据保护：" + root.ctrl.credentialProtectionText
                                + "。启动器不读取也不保存 Microsoft 账号密码；令牌只用于启动游戏，不显示、不复制、不写入日志。"
                              : ""
                    }
                }
            }
        }

        // ---- 在线状态 / 失败提示 ----
        QQC2.Label {
            objectName: "accountStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            visible: root.ctrl && root.ctrl.statusText !== ""
            color: Kirigami.Theme.neutralTextColor
            text: root.ctrl ? root.ctrl.statusText : ""
        }

        Kirigami.AbstractCard {
            objectName: "failureBanner"
            Layout.fillWidth: true
            visible: root.ctrl && root.ctrl.hasFailure
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: "dialog-warning"
                        implicitWidth: Kirigami.Units.iconSizes.smallMedium
                        implicitHeight: Kirigami.Units.iconSizes.smallMedium
                        color: Kirigami.Theme.negativeTextColor
                    }
                    QQC2.Label {
                        objectName: "failureTextLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.negativeTextColor
                        text: root.ctrl ? root.ctrl.failureText : ""
                    }
                }
                QQC2.Label {
                    objectName: "failureSuggestionLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.ctrl && root.ctrl.failureSuggestion !== ""
                          ? "恢复建议：" + root.ctrl.failureSuggestion : ""
                }
            }
        }

        // ---- 离线账号 ----
        Kirigami.AbstractCard {
            objectName: "offlineSection"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing

                Kirigami.Heading {
                    level: 2
                    text: "离线账号"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "离线账号只保存在本机、不联网；玩家名 1–16 个字符，不能包含空白。同名账号始终是同一名本地玩家。"
                }

                QQC2.Label {
                    objectName: "offlineEmptyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: !root.ctrl || root.ctrl.offlineAccountList.length === 0
                    color: Kirigami.Theme.neutralTextColor
                    text: "还没有离线账号 · 在下方输入玩家名新建一个。"
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Repeater {
                        id: offlineRepeater
                        objectName: "offlineRepeater"
                        model: root.ctrl ? root.ctrl.offlineAccountList : []
                        delegate: RowLayout {
                            id: offlineRow
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            objectName: "offlineAccountRow-" + offlineRow.modelData.key

                            Kirigami.Icon {
                                source: "user-identity"
                                implicitWidth: Kirigami.Units.iconSizes.small
                                implicitHeight: Kirigami.Units.iconSizes.small
                                color: modelData.selected ? Kirigami.Theme.highlightColor
                                                          : Kirigami.Theme.neutralTextColor
                            }
                            QQC2.Label {
                                objectName: "offlineAccountNameLabel"
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                font.bold: modelData.selected
                                color: Kirigami.Theme.textColor
                                text: modelData.name
                            }
                            Rectangle {
                                visible: modelData.selected
                                radius: Kirigami.Units.cornerRadius
                                color: Kirigami.Theme.highlightColor
                                implicitWidth: selectedOfflineText.implicitWidth
                                               + Kirigami.Units.largeSpacing
                                implicitHeight: selectedOfflineText.implicitHeight
                                                + Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    id: selectedOfflineText
                                    anchors.centerIn: parent
                                    text: "当前使用"
                                    color: Kirigami.Theme.highlightedTextColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            QQC2.Button {
                                objectName: "selectOfflineButton"
                                text: modelData.selected ? "已选择" : "选择"
                                enabled: !modelData.selected
                                onClicked: root.selectOffline(modelData.key)
                            }
                            QQC2.Button {
                                objectName: "deleteOfflineButton"
                                text: "删除"
                                onClicked: root.requestDeleteOffline(modelData.key, modelData.name)
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.TextField {
                        id: offlineNameField
                        objectName: "offlineNameField"
                        Layout.fillWidth: true
                        placeholderText: "输入玩家名（1–16 个字符）"
                        text: root.newOfflineName
                        onTextChanged: root.newOfflineName = text
                        onAccepted: {
                            if (createOfflineButton.enabled) createOfflineButton.clicked()
                        }
                    }
                    QQC2.Button {
                        id: createOfflineButton
                        objectName: "createOfflineButton"
                        text: "新建并选中"
                        enabled: root.ctrl && root.newOfflineName.trim() !== ""
                        onClicked: {
                            if (!root.ctrl) return
                            if (root.ctrl.createOrSelectOfflineAccount(root.newOfflineName.trim()))
                                root.newOfflineName = ""
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: root.ctrl && root.ctrl.currentAccountKind === "offline"
                    QQC2.Label {
                        text: "重命名所选离线账号："
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: renameOfflineField
                        objectName: "renameOfflineField"
                        Layout.fillWidth: true
                        placeholderText: "新的玩家名（1–16 个字符）"
                        text: root.renameOfflineName
                        onTextChanged: root.renameOfflineName = text
                    }
                    QQC2.Button {
                        objectName: "renameOfflineButton"
                        text: "重命名"
                        enabled: root.ctrl
                                 && root.renameOfflineName.trim() !== ""
                                 && root.renameOfflineName.trim() !== root.ctrl.currentAccountName
                        onClicked: {
                            if (!root.ctrl) return
                            if (root.ctrl.renameOfflineAccount(root.ctrl.selectedAccountKey,
                                                               root.renameOfflineName.trim()))
                                root.renameOfflineName = root.ctrl.currentAccountName
                        }
                    }
                }
            }
        }

        // ---- 微软账号 ----
        Kirigami.AbstractCard {
            objectName: "microsoftSection"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing

                Kirigami.Heading {
                    level: 2
                    text: "微软账号"
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "在微软官方页面完成登录以确认 Minecraft 游戏资格；浏览器登录使用授权码 + PKCE 经本机回环回调，"
                          + "设备码登录在微软官方页面输入一次性代码。启动器不读取、不保存 Microsoft 账号密码。"
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Button {
                        objectName: "signInBrowserButton"
                        text: root.signInButtonText()
                        highlighted: true
                        enabled: root.ctrl && !root.ctrl.signInPending && !root.ctrl.refreshPending
                        onClicked: {
                            if (root.ctrl) root.ctrl.signInMicrosoft()
                        }
                    }
                    QQC2.Button {
                        objectName: "signInDeviceButton"
                        text: "设备码登录"
                        enabled: root.ctrl && !root.ctrl.signInPending && !root.ctrl.refreshPending
                        onClicked: {
                            if (root.ctrl) root.ctrl.signInWithDeviceCode()
                        }
                    }
                    QQC2.Button {
                        objectName: "cancelSignInButton"
                        text: "取消登录"
                        visible: root.ctrl && root.ctrl.signInPending
                        onClicked: {
                            if (root.ctrl) root.ctrl.cancelSignIn()
                        }
                    }
                    Item { Layout.fillWidth: true }
                }

                RowLayout {
                    objectName: "signInProgressRow"
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    visible: root.ctrl && (root.ctrl.signInPending || root.ctrl.refreshPending)
                    QQC2.BusyIndicator {
                        objectName: "signInBusyIndicator"
                        running: parent.visible
                        implicitWidth: Kirigami.Units.iconSizes.smallMedium
                        implicitHeight: Kirigami.Units.iconSizes.smallMedium
                    }
                    QQC2.Label {
                        objectName: "signInProgressLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: {
                            if (!root.ctrl) return ""
                            if (root.ctrl.deviceCodeMode) return "等待在浏览器中输入设备码…"
                            if (root.ctrl.signInPending) return "正在完成微软登录，请稍候…"
                            return "正在刷新微软账号登录状态…"
                        }
                    }
                }

                // 设备码面板：代码与倒计时都来自控制器（只有登录活跃期间才计时）。
                Kirigami.AbstractCard {
                    objectName: "deviceCodePanel"
                    Layout.fillWidth: true
                    visible: root.ctrl && root.ctrl.deviceCodeMode
                    contentItem: ColumnLayout {
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.textColor
                            text: "请在系统浏览器打开验证页面，并输入下方一次性代码："
                        }
                        QQC2.Label {
                            objectName: "deviceCodeLabel"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            font.family: "monospace"
                            font.pixelSize: 30
                            font.bold: true
                            color: Kirigami.Theme.textColor
                            text: root.ctrl ? root.ctrl.deviceCode : ""
                        }
                        QQC2.Label {
                            objectName: "deviceCodeUriLabel"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideMiddle
                            color: Kirigami.Theme.neutralTextColor
                            text: root.ctrl ? root.ctrl.deviceVerificationUri : ""
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            QQC2.Button {
                                objectName: "copyDeviceCodeButton"
                                text: "复制代码"
                                enabled: root.ctrl && root.ctrl.deviceCode !== ""
                                onClicked: {
                                    if (root.ctrl) root.ctrl.copyDeviceCode()
                                }
                            }
                            QQC2.Button {
                                objectName: "openDeviceUriButton"
                                text: "打开验证页面"
                                enabled: root.ctrl && root.ctrl.deviceVerificationUri !== ""
                                onClicked: {
                                    if (root.ctrl) root.ctrl.openDeviceVerificationUri()
                                }
                            }
                            Item { Layout.fillWidth: true }
                            QQC2.Label {
                                objectName: "deviceCodeCountdownLabel"
                                text: root.ctrl ? "剩余 " + root.ctrl.deviceCodeExpiresIn + " 秒" : ""
                                color: root.ctrl && root.ctrl.deviceCodeExpiresIn <= 30
                                       ? Kirigami.Theme.negativeTextColor
                                       : Kirigami.Theme.textColor
                            }
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.neutralTextColor
                            text: "倒计时结束或点击取消后本次登录自动作废，不会切换身份。"
                        }
                    }
                }

                QQC2.Label {
                    objectName: "microsoftEmptyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: !root.ctrl || root.ctrl.microsoftAccountList.length === 0
                    color: Kirigami.Theme.neutralTextColor
                    text: "还没有微软账号 · 使用上方按钮登录；登录后可在多个微软账号之间切换。"
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Repeater {
                        model: root.ctrl ? root.ctrl.microsoftAccountList : []
                        delegate: RowLayout {
                            id: microsoftRow
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            objectName: "microsoftAccountRow-" + microsoftRow.modelData.rawKey

                            Kirigami.Icon {
                                source: "user-identity"
                                implicitWidth: Kirigami.Units.iconSizes.small
                                implicitHeight: Kirigami.Units.iconSizes.small
                                color: modelData.online ? Kirigami.Theme.positiveTextColor
                                                        : Kirigami.Theme.neutralTextColor
                            }
                            QQC2.Label {
                                objectName: "microsoftAccountNameLabel"
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                font.bold: modelData.selected
                                color: Kirigami.Theme.textColor
                                text: modelData.name
                            }
                            Rectangle {
                                visible: modelData.selected
                                radius: Kirigami.Units.cornerRadius
                                color: Kirigami.Theme.highlightColor
                                implicitWidth: selectedMicrosoftText.implicitWidth
                                               + Kirigami.Units.largeSpacing
                                implicitHeight: selectedMicrosoftText.implicitHeight
                                                + Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    id: selectedMicrosoftText
                                    anchors.centerIn: parent
                                    text: "当前使用"
                                    color: Kirigami.Theme.highlightedTextColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            Rectangle {
                                visible: modelData.online
                                radius: Kirigami.Units.cornerRadius
                                color: Kirigami.Theme.positiveTextColor
                                implicitWidth: onlineText.implicitWidth + Kirigami.Units.largeSpacing
                                implicitHeight: onlineText.implicitHeight + Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    id: onlineText
                                    anchors.centerIn: parent
                                    text: modelData.sessionOnly ? "仅本次会话" : "在线"
                                    color: Kirigami.Theme.backgroundColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            Rectangle {
                                visible: modelData.needsRelogin
                                radius: Kirigami.Units.cornerRadius
                                color: Kirigami.Theme.negativeBackgroundColor
                                implicitWidth: reloginText.implicitWidth + Kirigami.Units.largeSpacing
                                implicitHeight: reloginText.implicitHeight + Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    id: reloginText
                                    anchors.centerIn: parent
                                    text: "需重新登录"
                                    color: Kirigami.Theme.negativeTextColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            QQC2.Button {
                                objectName: "selectMicrosoftButton"
                                text: modelData.selected && modelData.online ? "已选择" : "切换"
                                enabled: !(modelData.selected && modelData.online)
                                onClicked: root.selectMicrosoft(modelData.key)
                            }
                            QQC2.Button {
                                objectName: "refreshMicrosoftAccountButton"
                                text: "刷新"
                                enabled: root.ctrl && !root.ctrl.signInPending && !root.ctrl.refreshPending
                                onClicked: root.refreshMicrosoft(modelData.key)
                            }
                            QQC2.Button {
                                objectName: "signOutMicrosoftButton"
                                text: "登出"
                                enabled: root.ctrl && !root.ctrl.signInPending
                                onClicked: root.requestSignOutMicrosoft(modelData.key, modelData.name)
                            }
                        }
                    }
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "刷新会重新向微软换取登录状态；刷新失败时保留所选账号并标为「需重新登录」，不会自动改用离线账号。"
                }
            }
        }

        // 离线账号删除确认。
        QQC2.Dialog {
            id: deleteOfflineDialog
            objectName: "deleteOfflineDialog"
            parent: root
            title: "删除离线账号"
            modal: true
            closePolicy: QQC2.Popup.CloseOnEscape
            width: Math.min(Kirigami.Units.gridUnit * 28,
                            parent ? parent.width - Kirigami.Units.gridUnit * 4
                                   : Kirigami.Units.gridUnit * 28)
            padding: Kirigami.Units.largeSpacing

            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                QQC2.Label {
                    objectName: "deleteOfflineMessageLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: "确定删除离线账号「" + root.pendingDeleteName + "」吗？"
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "删除只影响本机保存的离线账号，不会删除游戏实例、存档或模组。"
                }
            }
            footer: RowLayout {
                spacing: Kirigami.Units.smallSpacing
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "cancelDeleteOfflineButton"
                    text: "取消"
                    onClicked: deleteOfflineDialog.close()
                }
                QQC2.Button {
                    objectName: "confirmDeleteOfflineButton"
                    text: "删除"
                    highlighted: true
                    onClicked: {
                        if (root.ctrl) root.ctrl.removeOfflineAccount(root.pendingDeleteKey)
                        deleteOfflineDialog.close()
                    }
                }
            }
        }

        // 微软账号登出确认。
        QQC2.Dialog {
            id: signOutDialog
            objectName: "signOutMicrosoftDialog"
            parent: root
            title: "退出微软账号"
            modal: true
            closePolicy: QQC2.Popup.CloseOnEscape
            width: Math.min(Kirigami.Units.gridUnit * 28,
                            parent ? parent.width - Kirigami.Units.gridUnit * 4
                                   : Kirigami.Units.gridUnit * 28)
            padding: Kirigami.Units.largeSpacing

            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: "确定退出微软账号「" + root.pendingSignOutName + "」吗？"
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: "将删除本机保存的该账号登录凭据；已下载的游戏、实例与存档不受影响。"
                }
            }
            footer: RowLayout {
                spacing: Kirigami.Units.smallSpacing
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "cancelSignOutButton"
                    text: "取消"
                    onClicked: signOutDialog.close()
                }
                QQC2.Button {
                    objectName: "confirmSignOutButton"
                    text: "退出账号"
                    highlighted: true
                    onClicked: {
                        if (root.ctrl) root.ctrl.signOutMicrosoftAccount(root.pendingSignOutKey)
                        signOutDialog.close()
                    }
                }
            }
        }
    }

    Connections {
        target: root.ctrl
        function onCurrentIdentityChanged() {
            if (root.ctrl && root.ctrl.currentAccountKind === "offline")
                root.renameOfflineName = root.ctrl.currentAccountName
            else
                root.renameOfflineName = ""
        }
    }

    Component.onCompleted: {
        if (root.ctrl && root.ctrl.currentAccountKind === "offline")
            root.renameOfflineName = root.ctrl.currentAccountName
    }
}
