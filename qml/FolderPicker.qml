// 轻量目录选择器：替代 Qt 原生目录对话框（其选中项在深色/浅色主题下文字可能不可读）。
// 由三个入口按需 Loader 加载，关闭后卸载释放；只依赖 Qt 自带的 QtQuick.Controls 与 Qt.labs.folderlistmodel。
// 交互：单击选中、双击进入、方向键选中、Enter 进入、Left/Backspace 返回上级、Esc/取消 不触发选择；
// 路径输入 Enter/「转到」进入；隐藏目录始终显示并标注；软链接按逻辑路径浏览。
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import Qt.labs.folderlistmodel
import org.kde.kirigami as Kirigami

QQC2.Dialog {
    id: root
    objectName: "folderPicker"
    title: qsTrId("home.folder.title")
    modal: true
    focus: true
    parent: QQC2.Overlay.overlay
    anchors.centerIn: parent
    closePolicy: QQC2.Popup.CloseOnEscape
    padding: Kirigami.Units.largeSpacing
    width: Math.min(Kirigami.Units.gridUnit * 36,
                    parent ? parent.width - Kirigami.Units.gridUnit * 2 : Kirigami.Units.gridUnit * 36)
    height: Math.min(Kirigami.Units.gridUnit * 28,
                     parent ? parent.height - Kirigami.Units.gridUnit * 2 : Kirigami.Units.gridUnit * 28)

    // 调用方只在此信号后回填路径并关闭；取消/Esc 只关闭，不发出该信号。
    signal directoryChosen(string path)

    // 打开起点（解码后的本地路径；也可以是 file:// URL、文件或不存在路径，打开时自动回退到存在的父目录）。
    property string initialPath: ""
    // 当前正在浏览的目录（解码后的绝对路径）。
    property string currentFolder: ""
    // 单击选中的子目录（空表示未选中，此时确认按钮选择当前目录）。
    property string selectedPath: ""
    property int selectedIndex: -1
    // 错误按“文案工厂 + 原始动态文本”保存，展示为只读绑定；切换界面语言后随重译自动刷新。
    property var errorSpec: null
    property string errorRaw: ""
    readonly property string errorText: root.errorRaw.length > 0 ? root.errorRaw : (root.errorSpec ? root.errorSpec() : "")
    readonly property bool hasSelection: selectedPath.length > 0
    readonly property bool navigating: pendingPath.length > 0
    readonly property int selectedOutlineWidth: 2

    property string pendingPath: ""
    property bool pendingAccept: false
    property bool pendingFallback: false
    property var fallbackQueue: []
    property string probeFor: ""
    property string probeParent: ""
    property int themeRevision: 0

    // ---- 主题语义色直接取根弹层的 Kirigami.Theme（跟随 KDE 系统明暗与配色，不写死颜色）----
    // 选中对比度目标 >= 4.5:1：从 Kirigami 语义色及其明暗变体里按 WCAG 相对亮度挑选高对比前景；
    // 若主题默认的选中底色配任何语义前景都达不到 4.5，则改用其加深/提亮变体，保证可读。
    readonly property color rowForegroundColor: {
        themeRevision
        return bestForeground(Kirigami.Theme.backgroundColor)
    }
    readonly property color fieldBackgroundColor: {
        themeRevision
        return Kirigami.Theme.alternateBackgroundColor
    }
    readonly property color fieldForegroundColor: {
        themeRevision
        return bestForeground(fieldBackgroundColor)
    }
    readonly property color selectedBackgroundColor: {
        themeRevision
        return selectionPalette().bg
    }
    readonly property color selectedForegroundColor: {
        themeRevision
        return selectionPalette().fg
    }
    readonly property color errorTextColor: {
        themeRevision
        return contrastRatio(Kirigami.Theme.negativeTextColor, Kirigami.Theme.backgroundColor) >= 4.5
               ? Kirigami.Theme.negativeTextColor : rowForegroundColor
    }
    readonly property real selectedContrast: contrastRatio(selectedForegroundColor, selectedBackgroundColor)

    function channel(v) {
        return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)
    }
    function luminance(c) {
        if (!c)
            return 0
        return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b)
    }
    function contrastRatio(a, b) {
        if (!a || !b || a.a === 0 || b.a === 0)
            return 0
        const la = luminance(a)
        const lb = luminance(b)
        return (Math.max(la, lb) + 0.05) / (Math.min(la, lb) + 0.05)
    }
    function foregroundCandidates() {
        const t = Kirigami.Theme.textColor
        const bg = Kirigami.Theme.backgroundColor
        const alt = Kirigami.Theme.alternateBackgroundColor
        const ht = Kirigami.Theme.highlightedTextColor
        return [t, ht, alt, bg,
                Qt.darker(t, 1.8), Qt.lighter(t, 1.8),
                Qt.darker(bg, 1.8), Qt.lighter(bg, 1.8),
                Qt.darker(t, 3.0), Qt.lighter(t, 3.0),
                Qt.darker(bg, 3.0), Qt.lighter(bg, 3.0)]
    }
    function bestForeground(background) {
        const cands = foregroundCandidates()
        let best = null
        let bestRatio = -1
        for (let i = 0; i < cands.length; ++i) {
            const c = cands[i]
            if (!c || c.a === 0)
                continue
            const r = contrastRatio(c, background)
            if (r > bestRatio) {
                best = c
                bestRatio = r
            }
        }
        return best ? best : Kirigami.Theme.textColor
    }
    function selectionPalette() {
        const hl = Kirigami.Theme.highlightColor
        const bases = [hl, Qt.darker(hl, 1.35), Qt.lighter(hl, 1.5),
                       Qt.darker(hl, 1.8), Qt.lighter(hl, 1.9),
                       Qt.darker(hl, 2.4), Qt.lighter(hl, 2.6)]
        let best = null
        let bestRatio = -1
        for (let i = 0; i < bases.length; ++i) {
            const bg = bases[i]
            if (!bg || bg.a === 0)
                continue
            const fg = bestForeground(bg)
            const ratio = contrastRatio(fg, bg)
            if (ratio >= 4.5)
                return { bg: bg, fg: fg, ratio: ratio }
            if (ratio > bestRatio) {
                best = { bg: bg, fg: fg, ratio: ratio }
                bestRatio = ratio
            }
        }
        const fallbackFg = bestForeground(hl)
        return best ? best : { bg: hl, fg: fallbackFg, ratio: contrastRatio(fallbackFg, hl) }
    }

    // ---- 路径工具（解码后的本地路径；与 URL 互转都按段处理，保留空格、中文、#、%） ----
    function decodeUrlPath(url) {
        let s = String(url)
        if (s.indexOf("file://") === 0)
            s = s.substring(7)
        else if (s.indexOf("file:") === 0)
            s = s.substring(5)
        if (s.charAt(0) !== "/") {
            const slash = s.indexOf("/")
            s = slash >= 0 ? s.substring(slash) : "/"
        }
        const parts = s.split("/")
        for (let i = 0; i < parts.length; ++i) {
            try {
                parts[i] = decodeURIComponent(parts[i])
            } catch (e) {
                // 非法的百分号序列按字面保留；后续按不存在路径处理
            }
        }
        return parts.join("/")
    }
    function normalizePath(raw) {
        let text = String(raw === undefined || raw === null ? "" : raw).trim()
        if (text.length === 0)
            return ""
        if (text.indexOf("file:") === 0)
            text = decodeUrlPath(text)
        text = text.replace(/\/+/g, "/")
        if (text.charAt(0) !== "/")
            return ""
        const parts = text.split("/")
        const out = []
        for (let i = 0; i < parts.length; ++i) {
            const seg = parts[i]
            if (seg.length === 0 || seg === ".")
                continue
            if (seg === "..") {
                if (out.length > 0)
                    out.pop()
                continue
            }
            out.push(seg)
        }
        return "/" + out.join("/")
    }
    function parentOf(path) {
        const p = normalizePath(path)
        if (p.length <= 1 || p === "/")
            return "/"
        const idx = p.lastIndexOf("/")
        return idx <= 0 ? "/" : p.substring(0, idx)
    }
    // Qt 6.12 的 FolderListModel 打开 folder 时会把 URL 解码两次（QML 字符串转 QUrl 一次、模型内部一次），
    // 单次编码会让含字面量 # 与 % 的目录打不开；每段做两次 encodeURIComponent 后原样到达目标目录（见测试）。
    function toFolderUrl(path) {
        const parts = path.split("/")
        const out = []
        for (let i = 0; i < parts.length; ++i) {
            const seg = parts[i]
            if (seg.length === 0) {
                out.push("")
                continue
            }
            out.push(encodeURIComponent(encodeURIComponent(seg)))
        }
        return "file://" + out.join("/")
    }

    function setError(spec, raw) {
        root.errorSpec = spec || null
        root.errorRaw = raw || ""
    }

    // ---- 导航 ----
    // 可信目录（列表项/上级）：直接列出，不再探测。
    function openKnownDir(path) {
        pendingPath = ""
        pendingFallback = false
        fallbackQueue = []
        currentFolder = path
        pathField.text = path
        root.setError(null, "")
        selectedPath = ""
        selectedIndex = -1
        folderModel.folder = toFolderUrl(path)
        listView.forceActiveFocus()
    }
    // 输入/起始路径：先列父目录确认该名字确实是目录（区分文件、空目录与不存在路径；软链接按逻辑名匹配），
    // 避免把普通文件当目录选定；失败时回退到存在的父目录或报错并保持原目录。
    function requestDir(raw, fallback) {
        const p = normalizePath(raw)
        if (p.length === 0) {
            root.setError(function() { return qsTrId("home.folder.error.absolutePath") })
            return false
        }
        root.setError(null, "")
        selectedPath = ""
        selectedIndex = -1
        if (p === "/") {
            pendingPath = ""
            openKnownDir("/")
            if (pendingAccept) {
                pendingAccept = false
                finish("/")
            }
            return true
        }
        pendingPath = p
        pendingFallback = fallback === true
        probeFor = p
        probeParent = parentOf(p)
        probeRetryTimer.restart()
        probeTimer.restart()
        probeModel.folder = toFolderUrl(probeParent)
        return true
    }
    // 探测父目录列表：FolderListModel 的 Ready/行填充存在时序差，故用短间隔重试直到超时；
    // 按完整路径匹配（不只按名字），旧行不会误匹配到新目录。
    function probeEvaluate(final) {
        if (probeFor.length === 0)
            return
        const candidate = probeFor
        const basename = candidate.substring(candidate.lastIndexOf("/") + 1)
        let found = false
        for (let i = 0; i < probeModel.count; ++i) {
            if (probeModel.get(i, "fileName") === basename
                && normalizePath(probeModel.get(i, "filePath")) === candidate) {
                found = true
                break
            }
        }
        if (found) {
            finishProbe(true)
            return
        }
        if (final)
            finishProbe(false)
    }
    function finishProbe(valid) {
        if (probeFor.length === 0)
            return
        const candidate = probeFor
        probeFor = ""
        probeTimer.stop()
        probeRetryTimer.stop()
        pendingPath = ""
        if (valid) {
            pendingFallback = false
            fallbackQueue = []
            openKnownDir(candidate)
            if (pendingAccept) {
                pendingAccept = false
                finish(candidate)
            }
            return
        }
        if (pendingFallback && fallbackQueue.length > 0) {
            const parent = fallbackQueue.shift()
            pathField.text = parent
            requestDir(parent, true)
            return
        }
        pendingFallback = false
        fallbackQueue = []
        pendingAccept = false
        root.setError(function() { return qsTrId("home.folder.error.openFailed").arg(candidate) })
        pathField.text = currentFolder
    }
    function begin() {
        probeFor = ""
        probeParent = ""
        probeTimer.stop()
        probeRetryTimer.stop()
        root.setError(null, "")
        selectedPath = ""
        selectedIndex = -1
        pendingPath = ""
        pendingAccept = false
        pendingFallback = false
        fallbackQueue = []
        let start = normalizePath(initialPath)
        const queue = []
        if (start.length === 0) {
            start = "/"
        } else {
            let p = start
            while (p !== "/") {
                p = parentOf(p)
                queue.push(p)
            }
        }
        fallbackQueue = queue
        currentFolder = ""
        pathField.text = start
        if (start === "/") {
            fallbackQueue = []
            openKnownDir("/")
        } else {
            pendingFallback = true
            requestDir(start, true)
        }
    }
    function goToDirectory(raw) {
        requestDir(raw, false)
    }
    function navigateFromField() {
        const typed = normalizePath(pathField.text)
        if (typed.length === 0) {
            root.setError(function() { return qsTrId("home.folder.error.absolutePath") })
            return
        }
        root.setError(null, "")
        if (typed === currentFolder && pendingPath.length === 0) {
            pathField.text = typed
            listView.forceActiveFocus()
            return
        }
        requestDir(typed, false)
    }
    function goParent() {
        if (pendingPath.length > 0 || currentFolder.length === 0 || currentFolder === "/")
            return
        openKnownDir(parentOf(currentFolder))
    }
    function selectIndex(index) {
        if (index < 0 || index >= folderModel.count) {
            selectedIndex = -1
            selectedPath = ""
            return
        }
        selectedIndex = index
        selectedPath = normalizePath(folderModel.get(index, "filePath"))
    }
    function moveSelection(delta) {
        const count = folderModel.count
        if (count <= 0)
            return
        let next = (selectedIndex < 0 ? (delta > 0 ? 0 : count - 1) : selectedIndex + delta)
        if (next < 0)
            next = 0
        if (next >= count)
            next = count - 1
        selectIndex(next)
        listView.positionViewAtIndex(next, ListView.Contain)
    }
    function enterEntry(index) {
        if (index < 0 || index >= folderModel.count || pendingPath.length > 0)
            return
        const path = normalizePath(folderModel.get(index, "filePath"))
        if (path.length === 0)
            return
        openKnownDir(path)
    }
    function finish(path) {
        if (path.length === 0)
            return
        directoryChosen(path)
        root.close()
    }
    function confirmSelection() {
        if (pendingPath.length > 0) {
            pendingAccept = true
            return
        }
        const typed = normalizePath(pathField.text)
        if (typed.length === 0) {
            root.setError(function() { return qsTrId("home.folder.error.absolutePath") })
            return
        }
        if (typed !== currentFolder) {
            pendingAccept = true
            if (!requestDir(typed, false))
                pendingAccept = false
            return
        }
        finish(selectedPath.length > 0 ? selectedPath : currentFolder)
    }
    function cancel() {
        root.close()
    }

    onAboutToShow: {
        themeRevision = themeRevision + 1
        begin()
    }
    onOpened: {
        themeRevision = themeRevision + 1
        listView.forceActiveFocus()
    }
    onClosed: {
        probeTimer.stop()
        probeRetryTimer.stop()
        probeFor = ""
        probeParent = ""
        pendingPath = ""
        pendingAccept = false
        pendingFallback = false
        fallbackQueue = []
    }

    Shortcut {
        sequences: ["Escape"]
        enabled: root.opened
        onActivated: root.cancel()
    }

    FolderListModel {
        id: folderModel
        objectName: "folderPickerModel"
        showDirs: true
        showFiles: false
        showHidden: true
        showDirsFirst: true
    }
    FolderListModel {
        id: probeModel
        objectName: "folderPickerProbeModel"
        showDirs: true
        showFiles: false
        showHidden: true
        showDirsFirst: true
        onStatusChanged: {
            if (root.probeFor.length > 0)
                root.probeEvaluate(false)
        }
        onCountChanged: {
            if (root.probeFor.length > 0)
                root.probeEvaluate(false)
        }
    }
    Timer {
        id: probeRetryTimer
        interval: 25
        repeat: true
        onTriggered: root.probeEvaluate(false)
    }
    Timer {
        id: probeTimer
        interval: 400
        repeat: false
        onTriggered: root.probeEvaluate(true)
    }

    background: Rectangle {
        objectName: "folderPickerBackground"
        color: Kirigami.Theme.backgroundColor
        radius: Kirigami.Units.smallSpacing
        border.width: 1
        border.color: Kirigami.Theme.disabledTextColor
    }

    contentItem: ColumnLayout {
        spacing: Kirigami.Units.mediumSpacing

        Kirigami.Heading {
            Layout.fillWidth: true
            level: 3
            text: root.title
            color: root.rowForegroundColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.TextField {
                id: pathField
                objectName: "folderPickerPathField"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: qsTrId("home.folder.pathPlaceholder")
                selectByMouse: true
                color: root.fieldForegroundColor
                placeholderTextColor: root.fieldForegroundColor
                Accessible.name: qsTrId("home.folder.pathA11y")
                onTextEdited: root.setError(null, "")
                onAccepted: root.navigateFromField()
                background: Rectangle {
                    color: root.fieldBackgroundColor
                    radius: Kirigami.Units.smallSpacing
                    border.width: 1
                    border.color: pathField.activeFocus ? Kirigami.Theme.focusColor : Kirigami.Theme.disabledTextColor
                }
            }
            QQC2.Button {
                objectName: "folderPickerGoButton"
                text: qsTrId("home.folder.go")
                icon.name: "go-jump"
                Accessible.name: qsTrId("home.folder.goA11y")
                onClicked: root.navigateFromField()
            }
            QQC2.Button {
                objectName: "folderPickerUpButton"
                text: qsTrId("home.folder.up")
                icon.name: "go-up"
                enabled: !root.navigating && root.currentFolder.length > 0 && root.currentFolder !== "/"
                Accessible.name: qsTrId("home.folder.upA11y")
                onClicked: root.goParent()
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: Kirigami.Units.gridUnit * 5

            ListView {
                id: listView
                objectName: "folderPickerList"
                anchors.fill: parent
                clip: true
                focus: true
                model: folderModel
                spacing: Kirigami.Units.smallSpacing
                boundsBehavior: Flickable.StopAtBounds
                QQC2.ScrollBar.vertical: QQC2.ScrollBar { policy: QQC2.ScrollBar.AsNeeded }

                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
                        root.moveSelection(event.key === Qt.Key_Down ? 1 : -1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        // 只有选中行时才进入；没有选中项时不确认，避免误触
                        if (root.selectedIndex >= 0)
                            root.enterEntry(root.selectedIndex)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Right) {
                        if (root.selectedIndex >= 0)
                            root.enterEntry(root.selectedIndex)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Left || event.key === Qt.Key_Backspace) {
                        root.goParent()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Home) {
                        root.selectIndex(0)
                        event.accepted = true
                    } else if (event.key === Qt.Key_End) {
                        root.selectIndex(folderModel.count - 1)
                        event.accepted = true
                    }
                }

                delegate: Rectangle {
                    id: row
                    required property string fileName
                    required property string filePath
                    required property int index
                    objectName: "folderPickerRow" + index
                    readonly property bool selected: root.selectedIndex === index
                    readonly property bool hiddenDir: fileName.length > 0 && fileName.charAt(0) === "."
                    readonly property color foreground: selected ? root.selectedForegroundColor : root.rowForegroundColor
                    width: listView.width
                    height: Math.max(Kirigami.Units.gridUnit * 2, rowContent.implicitHeight + Kirigami.Units.smallSpacing)
                    radius: Kirigami.Units.smallSpacing
                    color: selected ? root.selectedBackgroundColor : "transparent"
                    border.width: selected ? root.selectedOutlineWidth : 1
                    border.color: selected ? root.selectedForegroundColor
                                           : (rowMouse.containsMouse ? Kirigami.Theme.focusColor : "transparent")

                    RowLayout {
                        id: rowContent
                        anchors.fill: parent
                        anchors.leftMargin: Kirigami.Units.smallSpacing
                        anchors.rightMargin: Kirigami.Units.smallSpacing
                        spacing: Kirigami.Units.smallSpacing

                        Kirigami.Icon {
                            objectName: "folderPickerCheck" + row.index
                            source: row.selected ? "dialog-ok-apply-symbolic" : "folder"
                            color: row.foreground
                            implicitWidth: Kirigami.Units.iconSizes.small
                            implicitHeight: Kirigami.Units.iconSizes.small
                            Layout.alignment: Qt.AlignVCenter
                        }
                        QQC2.Label {
                            objectName: "folderPickerName" + row.index
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.preferredWidth: 0
                            text: row.fileName
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                            wrapMode: Text.NoWrap
                            color: row.foreground
                            font.bold: row.selected
                            Accessible.name: qsTrId(row.selected ? "home.folder.a11y.selectedFolder" : "home.folder.a11y.folder").arg(row.fileName)
                        }
                        QQC2.Label {
                            objectName: "folderPickerHiddenBadge" + row.index
                            visible: row.hiddenDir
                            text: qsTrId("home.folder.hiddenBadge")
                            color: row.foreground
                            font.pointSize: Math.max(8, Kirigami.Theme.defaultFont.pointSize - 1)
                        }
                        QQC2.Label {
                            objectName: "folderPickerSelectedBadge" + row.index
                            visible: row.selected
                            text: qsTrId("home.folder.selectedBadge")
                            font.bold: true
                            color: row.foreground
                        }
                    }

                    MouseArea {
                        id: rowMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton
                        onClicked: {
                            listView.forceActiveFocus()
                            root.selectIndex(row.index)
                        }
                        onDoubleClicked: {
                            listView.forceActiveFocus()
                            root.enterEntry(row.index)
                        }
                    }
                }
            }

            QQC2.Label {
                objectName: "folderPickerEmpty"
                anchors.centerIn: parent
                width: Math.max(80, parent.width - Kirigami.Units.largeSpacing * 2)
                visible: folderModel.count === 0 && !root.navigating && root.currentFolder.length > 0 && root.errorText.length === 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: qsTrId("home.folder.empty")
                color: root.rowForegroundColor
            }
        }

        QQC2.Label {
            objectName: "folderPickerError"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            visible: root.errorText.length > 0
            text: root.errorText
            color: root.errorTextColor
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                wrapMode: Text.Wrap
                color: root.rowForegroundColor
                text: root.hasSelection
                      ? qsTrId("home.folder.hint.selected")
                      : qsTrId("home.folder.hint.idle")
            }
            QQC2.Button {
                objectName: "folderPickerCancelButton"
                text: qsTrId("home.common.cancel")
                Accessible.name: qsTrId("home.folder.cancelA11y")
                onClicked: root.cancel()
            }
            QQC2.Button {
                objectName: "folderPickerConfirmButton"
                text: root.hasSelection ? qsTrId("home.folder.confirm.selected") : qsTrId("home.folder.confirm.current")
                highlighted: true
                enabled: !root.navigating && root.currentFolder.length > 0
                Accessible.name: root.hasSelection ? qsTrId("home.folder.confirm.selected") : qsTrId("home.folder.confirm.current")
                onClicked: root.confirmSelection()
            }
        }
    }
}