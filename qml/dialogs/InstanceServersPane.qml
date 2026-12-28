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
    property string notice: ""
    property string errorText: ""
    property int pendingIndex: -1
    property string pendingName: ""

    readonly property bool editable: !root.gameRunning && !root.loadFailed && root.files !== null

    function load() {
        root.errorText = ""
        root.notice = ""
        root.loadFailed = false
        root.rows = []
        root.exists = false
        if (!root.files || root.instanceId.length === 0) return
        var result = root.files.servers(root.instanceId) || ({})
        if (result.ok !== true) {
            root.loadFailed = true
            root.errorText = result.error ? String(result.error) : root.fileError()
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
            root.notice = "已保存到 servers.dat（" + payload.length + " 个服务器）"
            return true
        }
        root.errorText = root.fileError()
        root.notice = ""
        return false
    }

    function addServer() {
        root.errorText = ""
        root.notice = ""
        if (root.gameRunning) {
            root.errorText = "游戏运行中：结束进程后再修改服务器列表。"
            return
        }
        var ip = ipField.text.trim()
        var name = nameField.text.trim()
        if (ip.length === 0) {
            root.errorText = "请填写服务器地址（例如 play.example.com 或 127.0.0.1:25565）。"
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
            root.notice = "已删除服务器并保存到 servers.dat"
        }
    }

    function statusText() {
        if (root.errorText.length > 0) return root.errorText
        if (root.notice.length > 0) return root.notice
        if (root.loadFailed) return ""
        if (root.rows.length === 0)
            return root.exists ? "servers.dat 里还没有服务器。" : "尚未添加服务器；添加并保存后会创建真实的 servers.dat。"
        return "共 " + root.rows.length + " 个服务器" + (root.exists ? "（位于 servers.dat）" : "（尚未写入 servers.dat）")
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
                text: "服务器（servers.dat）"
            }
            QQC2.Button {
                objectName: "serverRefreshButton"
                text: "刷新"
                icon.name: "view-refresh"
                onClicked: root.load()
            }
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            text: "这里显示并修改游戏「多人游戏」列表里真实存在的 servers.dat（位于实例目录）。服务器图标来自该文件；添加或删除会写回它。若文件无法解析，这里会只读显示原因，不会覆盖原文件。"
        }

        QQC2.Label {
            objectName: "serverRunningHint"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            font: Kirigami.Theme.smallFont
            color: Kirigami.Theme.neutralTextColor
            visible: root.gameRunning
            text: "游戏运行中：结束进程后才能修改服务器列表，避免与游戏写回 servers.dat 冲突。"
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label { text: "名称"; color: Kirigami.Theme.textColor }
            QQC2.TextField {
                id: nameField
                objectName: "serverNameField"
                Layout.preferredWidth: Kirigami.Units.gridUnit * 11
                placeholderText: "显示名称（留空则用地址）"
                enabled: root.editable
                onAccepted: root.addServer()
            }
            QQC2.Label { text: "地址"; color: Kirigami.Theme.textColor }
            QQC2.TextField {
                id: ipField
                objectName: "serverIpField"
                Layout.fillWidth: true
                Layout.maximumWidth: Kirigami.Units.gridUnit * 18
                placeholderText: "play.example.com 或 127.0.0.1:25565"
                enabled: root.editable
                onAccepted: root.addServer()
            }
            QQC2.Button {
                objectName: "serverAddButton"
                text: "添加服务器"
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
            text: root.loadFailed ? "" : "还没有服务器。在上方填写名称和地址，点击「添加服务器」保存后会创建 servers.dat；游戏里也能看到这些服务器。"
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
                            text: modelData.name && String(modelData.name).length > 0 ? String(modelData.name) : String(modelData.ip || "")
                            elide: Text.ElideMiddle
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            font: Kirigami.Theme.smallFont
                            color: Kirigami.Theme.neutralTextColor
                            elide: Text.ElideMiddle
                            text: modelData.ip ? String(modelData.ip) : ""
                        }
                    }
                    QQC2.Button {
                        objectName: "serverDelete-" + index
                        text: "删除"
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
            text: root.statusText()
        }
    }

    QQC2.Dialog {
        id: removeDialog
        objectName: "serverRemoveDialog"
        title: "删除服务器"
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
                text: "确定删除服务器「" + root.pendingName + "」？"
                wrapMode: Text.WrapAnywhere
            }
            QQC2.Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Kirigami.Theme.neutralTextColor
                text: "删除后会立即写回真实的 servers.dat；游戏下次启动或刷新多人游戏列表时不再显示该服务器。"
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                QQC2.Button {
                    objectName: "serverRemoveCancelButton"
                    text: "取消"
                    onClicked: removeDialog.close()
                }
                QQC2.Button {
                    objectName: "serverRemoveConfirmButton"
                    text: "删除服务器"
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
