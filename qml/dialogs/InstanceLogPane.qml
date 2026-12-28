// 实例日志分区：读取实例目录里的真实日志（logs/ 或崩溃报告/旧日志归档），
// 支持切换日志文件、搜索（选中并跳到匹配处）、换行、刷新、复制、导出与尾部跟随。
// 只读本地文件，不上传；只在用户操作或游戏运行状态变化时读取，不轮询。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

InstancePane {
    id: root
    objectName: group === "other" ? "instancePane-otherLogs" : "instancePane-logs"

    // "game"（logs/ 下的最新日志）或 "other"（启动日志 launcher-*.log、崩溃报告与旧日志归档）。
    property string group: "game"
    readonly property bool otherGroup: root.group === "other"

    property var entries: []
    property var logLabels: []
    property int logIndex: -1
    property string currentPath: ""
    property string logText: ""
    property real totalBytes: 0
    property bool truncated: false
    property bool searchVisible: false
    property string searchQuery: ""
    property var matches: []
    property int matchIndex: -1
    property bool wordWrap: true
    property bool followTail: true
    property string notice: ""
    property string errorText: ""
    readonly property bool hasLogs: root.entries.length > 0
    readonly property bool hasCurrent: root.currentPath.length > 0

    function statusText() {
        if (root.errorText.length > 0)
            return root.errorText
        if (!root.hasCurrent)
            return root.notice
        var parts = []
        if (root.truncated) {
            parts.push("仅显示末尾 " + root.formatSize(root.logText.length) + "（共 " + root.formatSize(root.totalBytes) + "）")
        } else {
            parts.push("共 " + root.formatSize(root.totalBytes))
        }
        if (root.notice.length > 0) parts.push(root.notice)
        return parts.join(" · ")
    }

    function refreshList(keepSelection) {
        root.notice = ""
        if (!root.files || root.instanceId.length === 0) {
            root.entries = []
            root.logLabels = []
            root.logIndex = -1
            root.currentPath = ""
            root.logText = ""
            return
        }
        var list = root.files.logs(root.instanceId, root.group)
        if (root.files.lastError) {
            root.errorText = String(root.files.lastError)
            root.entries = []
            root.logLabels = []
            root.logIndex = -1
            root.currentPath = ""
            root.logText = ""
            return
        }
        root.errorText = ""
        root.entries = list || []
        root.logLabels = root.entries.map(function(entry) { return entry.label || entry.name || entry.path })
        var index = -1
        if (keepSelection) {
            for (var i = 0; i < root.entries.length; ++i) {
                if (root.entries[i].path === root.currentPath) { index = i; break }
            }
        }
        if (index < 0) index = root.entries.length > 0 ? 0 : -1
        root.logIndex = index
        root.currentPath = index >= 0 ? root.entries[index].path : ""
        root.loadCurrent(keepSelection === true)
    }

    function selectIndex(index) {
        if (index < 0 || index >= root.entries.length) return
        root.logIndex = index
        root.currentPath = root.entries[index].path
        root.loadCurrent(false)
    }

    function loadCurrent(keepPosition) {
        root.notice = ""
        if (!root.hasCurrent || !root.files) {
            root.logText = ""
            root.totalBytes = 0
            root.truncated = false
            root.matches = []
            root.matchIndex = -1
            return
        }
        var flick = scroll.contentItem
        var previousY = flick ? flick.contentY : 0
        // 最多读取末尾 512 KiB：日志再大也不会一次性占满界面。
        var result = root.files.readLog(root.instanceId, root.currentPath, 512 * 1024)
        if (!result || result.ok !== true) {
            root.errorText = (result && result.error) ? String(result.error) : root.fileError()
            root.logText = ""
            root.totalBytes = 0
            root.truncated = false
            root.matches = []
            root.matchIndex = -1
            return
        }
        root.errorText = ""
        root.logText = result.text || ""
        root.totalBytes = Number(result.totalBytes || 0)
        root.truncated = result.truncated === true
        root.computeMatches(false)
        if (root.followTail) {
            root.scrollToEnd()
        } else if (keepPosition && flick) {
            Qt.callLater(function() {
                if (!scroll.contentItem) return
                var maxY = Math.max(0, scroll.contentItem.contentHeight - scroll.contentItem.height)
                scroll.contentItem.contentY = Math.min(previousY, maxY)
            })
        } else if (flick) {
            Qt.callLater(function() { if (scroll.contentItem) scroll.contentItem.contentY = 0 })
        }
    }

    function scrollToEnd() {
        Qt.callLater(function() {
            var flick = scroll.contentItem
            if (!flick) return
            flick.contentY = Math.max(0, flick.contentHeight - flick.height)
        })
    }

    function computeMatches(selectFirst) {
        var query = root.searchVisible ? root.searchQuery : ""
        var found = []
        root.matchIndex = -1
        if (query.length > 0 && root.logText.length > 0) {
            var hay = root.logText
            var needle = query
            var lowerHay = hay.toLowerCase()
            var lowerNeedle = needle.toLowerCase()
            if (lowerHay.length === hay.length && lowerNeedle.length === needle.length) {
                hay = lowerHay
                needle = lowerNeedle
            }
            var at = 0
            var limit = 5000
            while (found.length < limit) {
                var index = hay.indexOf(needle, at)
                if (index < 0) break
                found.push({ start: index, end: index + needle.length })
                at = index + Math.max(1, needle.length)
            }
        }
        root.matches = found
        if (found.length > 0) {
            root.matchIndex = 0
            if (selectFirst) root.highlightCurrent()
        } else if (logArea) {
            logArea.deselect()
        }
    }

    function highlightCurrent() {
        if (root.matchIndex < 0 || root.matchIndex >= root.matches.length || !logArea)
            return
        var match = root.matches[root.matchIndex]
        logArea.select(match.start, match.end)
        var rect = logArea.positionToRectangle(match.start)
        var flick = scroll.contentItem
        if (rect && flick) {
            var target = rect.y - Math.max(0, (flick.height - rect.height) / 2)
            flick.contentY = Math.max(0, Math.min(target, Math.max(0, flick.contentHeight - flick.height)))
        }
    }

    function nextMatch() {
        if (root.matches.length === 0) {
            root.computeMatches(true)
            return
        }
        root.matchIndex = (root.matchIndex + 1) % root.matches.length
        root.highlightCurrent()
    }

    function prevMatch() {
        if (root.matches.length === 0) {
            root.computeMatches(true)
            return
        }
        root.matchIndex = (root.matchIndex - 1 + root.matches.length) % root.matches.length
        root.highlightCurrent()
    }

    function toggleSearch() {
        root.searchVisible = !root.searchVisible
        if (root.searchVisible) {
            searchField.forceActiveFocus()
            root.computeMatches(true)
        } else {
            root.searchQuery = ""
            root.matches = []
            root.matchIndex = -1
            logArea.deselect()
        }
    }

    function copyLog() {
        root.notice = ""
        if (root.logText.length === 0) {
            root.notice = "没有可复制的日志"
            return
        }
        if (root.files && root.files.copyText(root.logText)) {
            root.errorText = ""
            root.notice = "已复制当前显示内容（" + root.formatSize(root.logText.length) + "）"
        } else {
            root.errorText = root.fileError()
        }
    }

    onGameRunningChanged: {
        // 游戏开始/结束时自动刷新日志列表；不启用定时器，不在空闲时轮询。
        root.refreshList(true)
    }
    onInstanceIdChanged: root.refreshList(false)
    onGroupChanged: root.refreshList(false)
    Component.onCompleted: root.refreshList(false)

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.smallSpacing

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                text: "日志文件"
                color: Kirigami.Theme.textColor
            }
            QQC2.ComboBox {
                id: logCombo
                objectName: "logFileCombo"
                Layout.fillWidth: true
                Layout.maximumWidth: Kirigami.Units.gridUnit * 24
                model: root.logLabels
                currentIndex: root.logIndex
                enabled: root.hasLogs
                onActivated: function(index) { root.selectIndex(index) }
            }
            QQC2.Button {
                objectName: "logRefreshButton"
                text: "刷新"
                icon.name: "view-refresh"
                onClicked: root.refreshList(true)
            }
            QQC2.Button {
                objectName: "logCopyButton"
                text: "复制"
                icon.name: "edit-copy"
                enabled: root.logText.length > 0
                onClicked: root.copyLog()
            }
            QQC2.Button {
                objectName: "logExportButton"
                text: "导出…"
                icon.name: "document-save-as"
                enabled: root.hasCurrent
                onClicked: exportDialog.open()
            }
        }

        Flow {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing

            QQC2.Button {
                objectName: "logSearchToggle"
                text: root.searchVisible ? "关闭搜索" : "搜索"
                icon.name: "edit-find"
                checkable: true
                checked: root.searchVisible
                onClicked: root.toggleSearch()
            }
            QQC2.TextField {
                id: searchField
                objectName: "logSearchField"
                visible: root.searchVisible
                width: Kirigami.Units.gridUnit * 12
                placeholderText: "搜索日志（不区分大小写）"
                onTextChanged: {
                    root.searchQuery = text
                    root.computeMatches(true)
                }
                Keys.onReturnPressed: root.nextMatch()
                Keys.onEnterPressed: root.nextMatch()
                Keys.onEscapePressed: root.toggleSearch()
            }
            QQC2.Label {
                objectName: "logSearchCount"
                visible: root.searchVisible
                color: Kirigami.Theme.neutralTextColor
                text: root.matches.length === 0
                      ? (root.searchQuery.length === 0 ? "" : "无匹配")
                      : (root.matchIndex + 1) + " / " + root.matches.length
            }
            QQC2.Button {
                objectName: "logSearchPrevButton"
                visible: root.searchVisible
                text: "上一处"
                enabled: root.matches.length > 0
                onClicked: root.prevMatch()
            }
            QQC2.Button {
                objectName: "logSearchNextButton"
                visible: root.searchVisible
                text: "下一处"
                enabled: root.matches.length > 0
                onClicked: root.nextMatch()
            }
            QQC2.CheckBox {
                objectName: "logWrapCheck"
                text: "换行"
                checked: root.wordWrap
                onToggled: root.wordWrap = checked
            }
            QQC2.CheckBox {
                objectName: "logFollowCheck"
                text: "尾部跟随"
                checked: root.followTail
                onToggled: {
                    root.followTail = checked
                    if (checked) root.scrollToEnd()
                }
            }
        }

        QQC2.Label {
            objectName: "logEmptyLabel"
            Layout.fillWidth: true
            Layout.fillHeight: true
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            visible: !root.hasLogs
            text: root.otherGroup
                  ? "还没有启动日志、崩溃报告或历史日志归档。\n启动游戏或游戏崩溃后，相关文件会出现在这里；点击「刷新」重新读取。"
                  : "还没有 Minecraft 日志。\n启动一次游戏后，logs/latest.log 会出现在这里；点击「刷新」重新读取。"
        }

        QQC2.ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            visible: root.hasLogs
            contentWidth: root.wordWrap ? availableWidth : Math.max(availableWidth, logArea.implicitWidth)
            contentHeight: logArea.implicitHeight

            QQC2.TextArea {
                id: logArea
                objectName: "logTextArea"
                readOnly: true
                selectByMouse: true
                persistentSelection: true
                text: root.logText
                textFormat: TextEdit.PlainText
                font.family: "monospace"
                color: Kirigami.Theme.textColor
                selectionColor: Kirigami.Theme.highlightColor
                selectedTextColor: Kirigami.Theme.highlightedTextColor
                leftPadding: Kirigami.Units.smallSpacing * 2
                rightPadding: Kirigami.Units.smallSpacing * 2
                topPadding: Kirigami.Units.smallSpacing * 2
                bottomPadding: Kirigami.Units.smallSpacing * 2
                wrapMode: root.wordWrap ? TextEdit.WrapAnywhere : TextEdit.NoWrap
                width: root.wordWrap ? scroll.availableWidth : Math.max(scroll.availableWidth, implicitWidth)
                background: Rectangle {
                    color: Kirigami.Theme.backgroundColor
                    border.width: 1
                    border.color: Kirigami.Theme.alternateBackgroundColor
                    radius: Kirigami.Units.smallSpacing
                }
            }
        }

        QQC2.Label {
            objectName: "logStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WrapAnywhere
            font: Kirigami.Theme.smallFont
            color: root.errorText.length > 0 ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            visible: root.errorText.length > 0 || root.hasCurrent || root.notice.length > 0
            text: root.statusText()
        }
    }

    FileDialog {
        id: exportDialog
        title: "导出日志"
        fileMode: FileDialog.SaveFile
        nameFilters: ["日志文件 (*.log *.txt)", "所有文件 (*)"]
        defaultSuffix: "log"
        onAccepted: {
            if (!root.files) return
            var target = root.files.localPath(selectedFile)
            if (target.length === 0) {
                root.errorText = "请选择导出位置"
                return
            }
            if (root.files.exportLog(root.instanceId, root.currentPath, target)) {
                root.errorText = ""
                root.notice = "已导出到 " + target
            } else {
                root.errorText = root.fileError()
                root.notice = ""
            }
        }
    }
}
