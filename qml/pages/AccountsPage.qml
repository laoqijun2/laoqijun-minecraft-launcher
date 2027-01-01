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
    title: qsTrId("home.nav.accounts")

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
        if (kind === "microsoft") return qsTrId("home.accounts.kind.microsoft")
        if (kind === "offline") return qsTrId("home.accounts.kind.offline")
        return qsTrId("home.accounts.kind.none")
    }

    function signInButtonText() {
        if (!root.ctrl) return qsTrId("home.common.signInMicrosoft")
        return root.ctrl.signInPending ? qsTrId("home.accounts.signIn.pending") : qsTrId("home.common.browserSignIn")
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
                        text: qsTrId("home.accounts.currentIdentity.title")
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
                            text: root.ctrl ? root.kindLabel(root.ctrl.currentAccountKind) : qsTrId("home.accounts.disconnected")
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
                        if (!root.ctrl) return qsTrId("home.accounts.disconnectedController")
                        if (root.ctrl.currentAccountName !== "") return root.ctrl.currentAccountName
                        return qsTrId("home.accounts.noAccount")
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
                                ? qsTrId("home.accounts.identity.microsoft.valid")
                                : qsTrId("home.accounts.identity.microsoft.relogin")
                        }
                        if (root.ctrl.currentAccountKind === "offline")
                            return qsTrId("home.accounts.identity.offline")
                        return qsTrId("home.accounts.identity.none")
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
                              ? qsTrId("home.accounts.credentialNote").arg(root.ctrl.credentialProtectionText)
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
                          ? qsTrId("home.common.recoverySuggestion").arg(root.ctrl.failureSuggestion) : ""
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
                    text: qsTrId("home.accounts.kind.offline")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.accounts.offline.intro")
                }

                QQC2.Label {
                    objectName: "offlineEmptyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: !root.ctrl || root.ctrl.offlineAccountList.length === 0
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.accounts.offline.empty")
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
                                    text: qsTrId("home.common.currentInUse")
                                    color: Kirigami.Theme.highlightedTextColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            QQC2.Button {
                                objectName: "selectOfflineButton"
                                text: modelData.selected ? qsTrId("home.common.selected") : qsTrId("home.accounts.select")
                                enabled: !modelData.selected
                                onClicked: root.selectOffline(modelData.key)
                            }
                            QQC2.Button {
                                objectName: "deleteOfflineButton"
                                text: qsTrId("home.common.delete")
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
                        placeholderText: qsTrId("home.accounts.offline.namePlaceholder")
                        text: root.newOfflineName
                        onTextChanged: root.newOfflineName = text
                        onAccepted: {
                            if (createOfflineButton.enabled) createOfflineButton.clicked()
                        }
                    }
                    QQC2.Button {
                        id: createOfflineButton
                        objectName: "createOfflineButton"
                        text: qsTrId("home.accounts.offline.create")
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
                        text: qsTrId("home.accounts.offline.renameLabel")
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.TextField {
                        id: renameOfflineField
                        objectName: "renameOfflineField"
                        Layout.fillWidth: true
                        placeholderText: qsTrId("home.accounts.offline.renamePlaceholder")
                        text: root.renameOfflineName
                        onTextChanged: root.renameOfflineName = text
                    }
                    QQC2.Button {
                        objectName: "renameOfflineButton"
                        text: qsTrId("home.accounts.offline.rename")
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
                    text: qsTrId("home.accounts.kind.microsoft")
                    color: Kirigami.Theme.textColor
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.accounts.microsoft.intro")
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
                        text: qsTrId("home.common.deviceCodeSignIn")
                        enabled: root.ctrl && !root.ctrl.signInPending && !root.ctrl.refreshPending
                        onClicked: {
                            if (root.ctrl) root.ctrl.signInWithDeviceCode()
                        }
                    }
                    QQC2.Button {
                        objectName: "cancelSignInButton"
                        text: qsTrId("home.common.cancelSignIn")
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
                            if (root.ctrl.deviceCodeMode) return qsTrId("home.accounts.progress.waitingDeviceCode")
                            if (root.ctrl.signInPending) return qsTrId("home.accounts.progress.signingIn")
                            return qsTrId("home.accounts.progress.refreshing")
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
                            text: qsTrId("home.accounts.deviceCode.prompt")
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
                                text: qsTrId("home.common.copyCode")
                                enabled: root.ctrl && root.ctrl.deviceCode !== ""
                                onClicked: {
                                    if (root.ctrl) root.ctrl.copyDeviceCode()
                                }
                            }
                            QQC2.Button {
                                objectName: "openDeviceUriButton"
                                text: qsTrId("home.common.openVerificationPage")
                                enabled: root.ctrl && root.ctrl.deviceVerificationUri !== ""
                                onClicked: {
                                    if (root.ctrl) root.ctrl.openDeviceVerificationUri()
                                }
                            }
                            Item { Layout.fillWidth: true }
                            QQC2.Label {
                                objectName: "deviceCodeCountdownLabel"
                                text: root.ctrl ? qsTrId("home.common.remainingSeconds").arg(root.ctrl.deviceCodeExpiresIn) : ""
                                color: root.ctrl && root.ctrl.deviceCodeExpiresIn <= 30
                                       ? Kirigami.Theme.negativeTextColor
                                       : Kirigami.Theme.textColor
                            }
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: Kirigami.Theme.neutralTextColor
                            text: qsTrId("home.accounts.deviceCode.note")
                        }
                    }
                }

                QQC2.Label {
                    objectName: "microsoftEmptyLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    visible: !root.ctrl || root.ctrl.microsoftAccountList.length === 0
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.accounts.microsoft.empty")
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
                                    text: qsTrId("home.common.currentInUse")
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
                                    text: modelData.sessionOnly ? qsTrId("home.accounts.badge.sessionOnly") : qsTrId("home.accounts.badge.online")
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
                                    text: qsTrId("home.accounts.badge.relogin")
                                    color: Kirigami.Theme.negativeTextColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            QQC2.Button {
                                objectName: "selectMicrosoftButton"
                                text: modelData.selected && modelData.online ? qsTrId("home.common.selected") : qsTrId("home.accounts.switch")
                                enabled: !(modelData.selected && modelData.online)
                                onClicked: root.selectMicrosoft(modelData.key)
                            }
                            QQC2.Button {
                                objectName: "refreshMicrosoftAccountButton"
                                text: qsTrId("home.accounts.refresh")
                                enabled: root.ctrl && !root.ctrl.signInPending && !root.ctrl.refreshPending
                                onClicked: root.refreshMicrosoft(modelData.key)
                            }
                            QQC2.Button {
                                objectName: "signOutMicrosoftButton"
                                text: qsTrId("home.accounts.signOut")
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
                    text: qsTrId("home.accounts.refreshNote")
                }
            }
        }

        // 离线账号删除确认。
        QQC2.Dialog {
            id: deleteOfflineDialog
            objectName: "deleteOfflineDialog"
            parent: root
            title: qsTrId("home.accounts.delete.title")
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
                    text: qsTrId("home.accounts.delete.message").arg(root.pendingDeleteName)
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.accounts.delete.note")
                }
            }
            footer: RowLayout {
                spacing: Kirigami.Units.smallSpacing
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "cancelDeleteOfflineButton"
                    text: qsTrId("home.common.cancel")
                    onClicked: deleteOfflineDialog.close()
                }
                QQC2.Button {
                    objectName: "confirmDeleteOfflineButton"
                    text: qsTrId("home.common.delete")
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
            title: qsTrId("home.accounts.signOut.title")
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
                    text: qsTrId("home.accounts.signOut.message").arg(root.pendingSignOutName)
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.neutralTextColor
                    text: qsTrId("home.accounts.signOut.note")
                }
            }
            footer: RowLayout {
                spacing: Kirigami.Units.smallSpacing
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "cancelSignOutButton"
                    text: qsTrId("home.common.cancel")
                    onClicked: signOutDialog.close()
                }
                QQC2.Button {
                    objectName: "confirmSignOutButton"
                    text: qsTrId("home.accounts.signOut.confirm")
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
