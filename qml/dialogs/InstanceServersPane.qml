// 服务器分区：读取实例目录里的真实 servers.dat（Java 版未压缩 raw NBT，兼容旧 gzip），显示服务器名称、地址与图标；
// 添加/删除服务器后写回真实的 servers.dat；无法解析时只读并说明原因，不覆盖原文件。
// 游戏运行中禁止修改（避免与游戏退出时写回冲突）。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: "instancePane-servers"

    property var rows: []
    property bool exists: false
    property bool loadFailed: false
    property var noticeSpec: null
    property string noticeRaw: ""
    // 局部提示/错误与文件服务错误快照都依赖 localeRevision 重算；语言热切换只重渲染文本，
    // 不重读 servers.dat、不改已加载的服务器列表与输入框内容。
    readonly property string notice: {
        var lang = root.localeRevision
        return root.noticeRaw.length > 0 ? root.noticeRaw : (root.noticeSpec ? root.noticeSpec() : "")
    }
    property var errorSpec: null
    property string errorRaw: ""
    readonly property string errorText: {
        var lang = root.localeRevision
        if (root.fileErrorSnapshot) return root.renderFileErrorSnapshot(root.fileErrorSnapshot)
        return root.errorRaw.length > 0 ? root.errorRaw : (root.errorSpec ? root.errorSpec() : "")
    }

    function setNotice(spec, raw) { root.noticeSpec = spec || null; root.noticeRaw = raw || "" }
    function setError(spec, raw, snapshot) {
        root.errorSpec = spec || null
        root.errorRaw = raw || ""
        root.fileErrorSnapshot = snapshot || null
    }
    property int pendingIndex: -1
    property string pendingName: ""

    readonly property bool editable: !root.gameRunning && !root.loadFailed && root.files !== null

    function load() {
        root.setError(null)
        root.setNotice(null)
        root.loadFailed = false
        root.rows = []
        root.exists = false
        if (!root.files || root.instanceId.length === 0) return
        var result = root.files.servers(root.instanceId) || ({})
        if (result.ok !== true) {
            root.loadFailed = true
            // 失败 map 自带稳定快照；不重读 servers.dat 即可在语言切换后重渲染失败原因。
            root.setFileError(result.error, result.errorMessage)
            return
        }
        root.exists = result.exists === true
        root.rows = result.servers || []
    }

    function saveRows(nextRows) {
        if (!root.files || root.gameRunning || root.loadFailed) return false
        var payload = []
        for (var i = 0; i < nextRows.length; ++i) {
            var row = nextRows[i] || ({})
            // acceptTextures 三态：-1 缺失（游戏会询问）、0 拒绝、1 允许；新增默认缺失。
            var rawAccept = row.acceptTextures
            var accept = (rawAccept === 0 || rawAccept === 1) ? rawAccept : (rawAccept === true ? 1 : (rawAccept === false ? 0 : -1))
            payload.push({
                name: row.name ? String(row.name) : "",
                ip: row.ip ? String(row.ip) : "",
                icon: row.icon ? String(row.icon) : "",
                acceptTextures: accept
            })
        }
        if (root.files.saveServers(root.instanceId, payload)) {
            root.load()
            root.setNotice(function() { return qsTrId("files.servers.notice.saved").arg(payload.length) })
            return true
        }
        root.setFileError("")
        root.setNotice(null)
        return false
    }

    function addServer() {
        root.setError(null)
        root.setNotice(null)
        if (root.gameRunning) {
            root.setError(function() { return qsTrId("files.servers.error.running") })
            return
        }
        var ip = ipField.text.trim()
        var name = nameField.text.trim()
        if (ip.length === 0) {
            root.setError(function() { return qsTrId("files.servers.error.addressRequired") })
            return
        }
        if (name.length === 0) name = ip
        var next = root.rows.slice()
        next.push({ name: name, ip: ip, icon: "", iconUrl: "", acceptTextures: -1 })
        if (root.saveRows(next)) {
            nameField.text = ""
            ipField.text = ""
        }
    }

    function askRemove(index) {
        if (index < 0 || index >= root.rows.length || root.gameRunning) return
        root.pendingIndex = index
        root.pendingName = root.rows[index].name || root.rows[index].ip || ""
        removeDialog.open()
    }

    function confirmRemove() {
        if (root.pendingIndex < 0 || root.pendingIndex >= root.rows.length) return
        var next = root.rows.slice()
        var removed = next.splice(root.pendingIndex, 1)
        root.pendingIndex = -1
        root.pendingName = ""
        if (root.saveRows(next)) {
            root.setNotice(function() { return qsTrId("files.servers.notice.removed") })
        }
    }

    function statusText() {
        var lang = root.localeRevision
        if (root.errorText.length > 0) return root.errorText
        if (root.notice.length > 0) return root.notice
        if (root.loadFailed) return ""
        if (root.rows.length === 0)
            return root.exists ? qsTrId("files.servers.empty.exists") : qsTrId("files.servers.empty.none")
        return root.exists ? qsTrId("files.servers.count.inFile").arg(root.rows.length) : qsTrId("files.servers.count.notInFile").arg(root.rows.length)
    }

    onInstanceIdChanged: root.load()
    onGameRunningChanged: root.load()
    Component.onCompleted: root.load()

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.smallSpacing

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 2
                text: qsTrId("files.servers.heading")
            }
            QQC2.Button {
                objectName: "serverRefreshButton"
                text: qsTrId("files.common.refresh")
                icon.name: "view-refresh"
                onClicked: root.load()
            }
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            text: qsTrId("files.servers.intro")
        }

        QQC2.Label {
            objectName: "serverRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: qsTrId("files.servers.runningHint")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label { text: qsTrId("files.servers.field.name"); color: Kirigami.Theme.textColor }
            QQC2.TextField {
                id: nameField
                objectName: "serverNameField"
                Layout.preferredWidth: Kirigami.Units.gridUnit * 11
                placeholderText: qsTrId("files.servers.placeholder.name")
                enabled: root.editable
                onAccepted: root.addServer()
            }
            QQC2.Label { text: qsTrId("files.servers.field.address"); color: Kirigami.Theme.textColor }
            QQC2.TextField {
                id: ipField
                objectName: "serverIpField"
                Layout.fillWidth: true
                Layout.maximumWidth: Kirigami.Units.gridUnit * 18
                placeholderText: qsTrId("files.servers.placeholder.address")
                enabled: root.editable
                onAccepted: root.addServer()
            }
            QQC2.Button {
                objectName: "serverAddButton"
                text: qsTrId("files.servers.add")
                icon.name: "list-add"
                enabled: root.editable
                onClicked: root.addServer()
            }
        }

        QQC2.Label {
            objectName: "serverEmptyLabel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            visible: root.rows.length === 0 && root.errorText.length === 0
            text: root.loadFailed ? "" : qsTrId("files.servers.empty.hint")
        }

        ListView {
            id: serverList
            objectName: "serverList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: Kirigami.Units.smallSpacing
            visible: root.rows.length > 0
            model: root.rows
            delegate: Rectangle {
                width: ListView.view ? ListView.view.width : 0
                implicitHeight: serverRow.implicitHeight + Kirigami.Units.smallSpacing * 2
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.backgroundColor

                RowLayout {
                    id: serverRow
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: Kirigami.Units.smallSpacing
                    anchors.rightMargin: Kirigami.Units.smallSpacing
                    spacing: Kirigami.Units.smallSpacing

                    Image {
                        objectName: "serverIcon-" + index
                        visible: modelData.iconUrl !== undefined && modelData.iconUrl !== null && String(modelData.iconUrl).length > 0
                        source: visible ? String(modelData.iconUrl) : ""
                        sourceSize: Qt.size(32, 32)
                        fillMode: Image.PreserveAspectCrop
                        asynchronous: true
                        cache: false
                        Layout.preferredWidth: 32
                        Layout.preferredHeight: 32
                    }
                    Kirigami.Icon {
                        visible: !(modelData.iconUrl !== undefined && modelData.iconUrl !== null && String(modelData.iconUrl).length > 0)
                        source: "network-server"
                        implicitWidth: 32
                        implicitHeight: 32
                        color: Kirigami.Theme.textColor
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        QQC2.Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: modelData.name && String(modelData.name).length > 0 ? String(modelData.name) : String(modelData.ip || "")
                            elide: Text.ElideMiddle
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            font: Kirigami.Theme.smallFont
                            color: Kirigami.Theme.neutralTextColor
                            elide: Text.ElideMiddle
                            textFormat: Text.PlainText
                            text: modelData.ip ? String(modelData.ip) : ""
                        }
                    }
                    QQC2.Button {
                        objectName: "serverDelete-" + index
                        text: qsTrId("files.common.delete")
                        enabled: root.editable
                        onClicked: root.askRemove(index)
                    }
                }
            }
        }

        QQC2.Label {
            objectName: "serverStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WrapAnywhere
            font: Kirigami.Theme.smallFont
            color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            visible: root.statusText().length > 0
            textFormat: Text.PlainText
            text: root.statusText()
        }
    }

    QQC2.Dialog {
        id: removeDialog
        objectName: "serverRemoveDialog"
        title: qsTrId("files.servers.remove.title")
        modal: true
        anchors.centerIn: QQC2.Overlay.overlay
        closePolicy: QQC2.Popup.CloseOnEscape
        width: Math.min(Kirigami.Units.gridUnit * 24, parent ? parent.width - Kirigami.Units.gridUnit * 4 : Kirigami.Units.gridUnit * 24)
        padding: Kirigami.Units.largeSpacing
        contentItem: ColumnLayout {
            spacing: Kirigami.Units.largeSpacing
            Kirigami.Heading {
                Layout.fillWidth: true
                level: 3
                textFormat: Text.PlainText
                text: qsTrId("files.servers.remove.confirmTitle").arg(root.pendingName)
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: qsTrId("files.servers.remove.body")
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "serverRemoveCancelButton"
                    text: qsTrId("files.common.cancel")
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "serverRemoveConfirmButton"
                    text: qsTrId("files.servers.remove.confirm")
                    highlighted: true
                    onClicked: {
                        removeDialog.close()
                        root.confirmRemove()
                    }
                }
            }
        }
    }
}