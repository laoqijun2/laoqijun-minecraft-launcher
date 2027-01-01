// 实例日志分区：读取实例目录里的真实日志（logs/ 或崩溃报告/旧日志归档），
// 支持切换日志文件、搜索（选中并跳到匹配处）、换行、刷新、复制、导出与尾部跟随。
// 只读本地文件，不上传；只在用户操作或游戏运行状态变化时读取，不轮询。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

InstancePane {
    id: root
    objectName: group === "other" ? "instancePane-otherLogs" : "instancePane-logs"

    // "game"（logs/ 下的最新日志）或 "other"（启动日志 launcher-*.log、崩溃报告与旧日志归档）。
    property string group: "game"
    readonly property bool otherGroup: root.group === "other"

    property var entries: []
    // 日志分类前缀按当前语言从 entry.kind 重新求值：读取 localeRevision 建立语言依赖，
    // 切换语言只重算标签；不重读日志、不清空日志内容与选区。
    readonly property var logLabels: {
        var lang = root.localeRevision
        return root.entries.map(function(entry) {
            var kind = String(entry.kind || "")
            var prefix = ""
            if (kind === "crash") prefix = qsTrId("imports.files.logs.label_crash")
            else if (kind === "launcher") prefix = qsTrId("imports.files.logs.label_launcher")
            else if (kind === "archive") prefix = qsTrId("imports.files.logs.label_archive")
            return prefix + String(entry.name || entry.path || "")
        })
    }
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
    property var noticeSpec: null
    property string noticeRaw: ""
    // 局部提示/错误与文件服务错误快照都依赖 localeRevision 重算；语言热切换只重渲染文本，
    // 不重读日志、不改选中文件/日志内容/搜索/滚动位置。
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
    readonly property bool hasLogs: root.entries.length > 0
    readonly property bool hasCurrent: root.currentPath.length > 0

    function statusText() {
        var lang = root.localeRevision
        if (root.errorText.length > 0)
            return root.errorText
        if (!root.hasCurrent)
            return root.notice
        var parts = []
        if (root.truncated) {
            parts.push(Format.formatArgs(qsTrId("files.logs.status.truncated"), [root.formatSize(root.logText.length), root.formatSize(root.totalBytes)]))
        } else {
            parts.push(qsTrId("files.logs.status.total").arg(root.formatSize(root.totalBytes)))
        }
        if (root.notice.length > 0) parts.push(root.notice)
        return parts.join(" · ")
    }

    function refreshList(keepSelection) {
        root.setNotice(null)
        if (!root.files || root.instanceId.length === 0) {
            root.entries = []
            root.logIndex = -1
            root.currentPath = ""
            root.logText = ""
            return
        }
        var list = root.files.logs(root.instanceId, root.group)
        if (root.files.lastError) {
            root.setFileError("")
            root.entries = []
            root.logIndex = -1
            root.currentPath = ""
            root.logText = ""
            return
        }
        root.setError(null)
        root.entries = list || []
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
        root.setNotice(null)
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
            // 失败 map 自带稳定快照；不重读日志即可在语言切换后重渲染失败原因。
            root.setFileError((result && result.error) ? String(result.error) : "",
                              (result && result.errorMessage) ? result.errorMessage : null)
            root.logText = ""
            root.totalBytes = 0
            root.truncated = false
            root.matches = []
            root.matchIndex = -1
            return
        }
        root.setError(null)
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
        root.setNotice(null)
        if (root.logText.length === 0) {
            root.setNotice(function() { return qsTrId("files.logs.notice.nothingToCopy") })
            return
        }
        var copiedSize = root.formatSize(root.logText.length)
        if (root.files && root.files.copyText(root.logText)) {
            root.setError(null)
            root.setNotice(function() { return qsTrId("files.logs.notice.copied").arg(copiedSize) })
        } else {
            root.setFileError("")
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
                text: qsTrId("files.logs.fileLabel")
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
                text: qsTrId("files.common.refresh")
                icon.name: "view-refresh"
                onClicked: root.refreshList(true)
            }
            QQC2.Button {
                objectName: "logCopyButton"
                text: qsTrId("files.logs.copy")
                icon.name: "edit-copy"
                enabled: root.logText.length > 0
                onClicked: root.copyLog()
            }
            QQC2.Button {
                objectName: "logExportButton"
                text: qsTrId("files.logs.export")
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
                text: root.searchVisible ? qsTrId("files.logs.search.close") : qsTrId("files.logs.search.open")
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
                placeholderText: qsTrId("files.logs.search.placeholder")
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
                      ? (root.searchQuery.length === 0 ? "" : qsTrId("files.logs.search.noMatch"))
                      : Format.formatArgs(qsTrId("files.logs.search.count"), [root.matchIndex + 1, root.matches.length])
            }
            QQC2.Button {
                objectName: "logSearchPrevButton"
                visible: root.searchVisible
                text: qsTrId("files.logs.search.prev")
                enabled: root.matches.length > 0
                onClicked: root.prevMatch()
            }
            QQC2.Button {
                objectName: "logSearchNextButton"
                visible: root.searchVisible
                text: qsTrId("files.logs.search.next")
                enabled: root.matches.length > 0
                onClicked: root.nextMatch()
            }
            QQC2.CheckBox {
                objectName: "logWrapCheck"
                text: qsTrId("files.logs.wrap")
                checked: root.wordWrap
                onToggled: root.wordWrap = checked
            }
            QQC2.CheckBox {
                objectName: "logFollowCheck"
                text: qsTrId("files.logs.follow")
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
                  ? qsTrId("files.logs.empty.other")
                  : qsTrId("files.logs.empty.game")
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
            textFormat: Text.PlainText
            text: root.statusText()
        }
    }

    FileDialog {
        id: exportDialog
        title: qsTrId("files.logs.export.title")
        fileMode: FileDialog.SaveFile
        acceptLabel: qsTrId("files.common.save")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("files.logs.export.filter.log"), qsTrId("files.files.filter.all")]
        defaultSuffix: "log"
        onAccepted: {
            if (!root.files) return
            var target = root.files.localPath(selectedFile)
            if (target.length === 0) {
                root.setError(function() { return qsTrId("files.logs.export.chooseTarget") })
                return
            }
            if (root.files.exportLog(root.instanceId, root.currentPath, target)) {
                root.setError(null)
                root.setNotice(function() { return qsTrId("files.logs.notice.exported").arg(target) })
            } else {
                root.setFileError("")
                root.setNotice(null)
            }
        }
    }
}