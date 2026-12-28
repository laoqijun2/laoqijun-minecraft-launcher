pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import ".." as Shared

// 下载页（HMCL 式）：顶部搜索与下载源状态 → 自动安装 → 手动安装（版本分区列表 + 详情：
// 加载器/OptiFine/安装清单）→ 其他下载占位。状态全部来自 DownloadController（上下文属性
// downloads）；QML 只绑定属性与调用 Q_INVOKABLE，不推断业务、不轮询。
QQC2.ScrollView {
    id: page
    objectName: "page-download"
    implicitWidth: 0
    implicitHeight: 0
    clip: true
    padding: Kirigami.Units.largeSpacing
    rightPadding: padding + QQC2.ScrollBar.vertical.implicitWidth
    contentWidth: availableWidth
    contentHeight: pageColumn.height
    readonly property bool compact: availableWidth < Kirigami.Units.gridUnit * 50

    // 上下文属性 downloads（DownloadController）；独立测试可注入假对象。
    property var ctrl: (typeof downloads !== "undefined" ? downloads : null)
    property var appController: (typeof app !== "undefined" ? app : null)
    // 整合包导入入口由主窗口的添加实例窗口承接；独立加载/测试时发出信号。
    signal packImportRequested()

    // ---- 派生只读状态（便于绑定与测试） ----
    readonly property string selectedId: page.ctrl ? (page.ctrl.selectedVersionId || "") : ""
    readonly property var selectedVersion: page.ctrl && page.ctrl.selectedVersionId !== ""
                                              ? page.ctrl.selectedVersion : ({})
    readonly property bool previewReady: page.ctrl ? page.ctrl.previewReady === true : false
    readonly property bool previewLoading: page.ctrl ? page.ctrl.previewLoading === true : false
    readonly property bool previewGated: page.ctrl ? page.ctrl.previewGated === true : false
    readonly property string previewError: page.ctrl ? (page.ctrl.previewError || "") : ""
    readonly property bool catalogLoading: page.ctrl ? page.ctrl.catalogLoading === true : false
    readonly property bool catalogLoaded: page.ctrl ? page.ctrl.catalogLoaded === true : false
    readonly property string catalogError: page.ctrl ? (page.ctrl.catalogError || "") : ""
    readonly property bool catalogEmpty: page.ctrl ? page.ctrl.catalogEmpty === true : false
    readonly property bool catalogBusy: page.catalogLoading && !page.catalogLoaded
    readonly property var versionModel: page.ctrl ? page.ctrl.versionModel : null
    readonly property bool listEmpty: page.versionModel ? page.versionModel.empty === true : true
    readonly property var installSummary: page.ctrl ? page.ctrl.installSummary : ({})
    readonly property string installState: page.ctrl ? (page.ctrl.installState || "idle") : "idle"
    readonly property bool installing: page.ctrl ? page.ctrl.installing === true : false
    readonly property string sourceStatus: {
        if (page.appController && page.appController.sourceStatusText
                && String(page.appController.sourceStatusText).length > 0)
            return String(page.appController.sourceStatusText)
        return page.ctrl ? (page.ctrl.catalogSourceText || "") : ""
    }
    readonly property var currentLoaderFamily: {
        if (!page.ctrl)
            return null
        var families = page.ctrl.loaderFamilies || []
        var key = page.ctrl.loaderFamily || ""
        for (var i = 0; i < families.length; ++i) {
            if (families[i].key === key)
                return families[i]
        }
        return null
    }
    readonly property var currentLoaderEntries: page.currentLoaderFamily
                                                         ? (page.currentLoaderFamily.entries || []) : []
    // 当前选中的加载器族自己的状态（例如「只安装原版游戏」「Fabric Loader：1 个可用构建…」）；
    // 家族不可用时优先给出该族错误；找不到家族时回落到控制器的全局加载器状态。
    readonly property string loaderStatusText: {
        if (!page.ctrl)
            return ""
        if (page.currentLoaderFamily) {
            var familyError = page.currentLoaderFamily.error || ""
            if (familyError !== "")
                return familyError
            var familyStatus = page.currentLoaderFamily.status || ""
            if (familyStatus !== "")
                return familyStatus
        }
        return page.ctrl.loaderStatus || ""
    }
    readonly property bool loaderHasError: {
        if (!page.ctrl)
            return false
        if (page.currentLoaderFamily && (page.currentLoaderFamily.error || "") !== "")
            return true
        return (page.ctrl.loaderError || "") !== ""
    }

    // ---- 小工具：把本地 file URL 还原为路径（FileDialog 选择结果交给控制器做校验） ----
    function localPath(url) {
        var text = String(url)
        if (text.indexOf("file://") === 0)
            text = decodeURIComponent(text.substring(7))
        return text
    }

    // 整合包导入：打开添加实例窗口的「导入整合包」页签（由主窗口统一管理窗口生命周期）。
    function openPackImport() {
        var host = Window.window
        if (host && typeof host.openNewInstanceWindow === "function") {
            host.openNewInstanceWindow("pack")
            return
        }
        page.packImportRequested()
    }

    // ---- 版本列表交互（行点击/键盘激活、分区折叠） ----
    function activateRow(row) {
        if (!page.ctrl || !row)
            return
        if (row.isHeader) {
            if (page.ctrl.versionModel)
                page.ctrl.versionModel.toggleSection(row.partition)
        } else if (row.versionId) {
            page.ctrl.selectVersion(row.versionId)
        }
    }
    function toggleSection(partitionKey) {
        if (page.ctrl && page.ctrl.versionModel)
            page.ctrl.versionModel.toggleSection(partitionKey)
    }
    function chooseVersion(versionId) {
        if (page.ctrl)
            page.ctrl.selectVersion(versionId)
    }
    function clearSearch() {
        searchField.text = ""
    }
    function applySearch(text) {
        if (page.ctrl && page.ctrl.versionModel
                && page.ctrl.versionModel.search !== text)
            page.ctrl.versionModel.setSearch(text)
    }

    // ---- 自动安装下拉框的当前项 ----
    function autoVersionIndex() {
        if (!page.ctrl || !page.ctrl.autoVersion)
            return -1
        return page.ctrl.autoVersion === "latestSnapshot" ? 1 : 0
    }
    function autoVersionInfo() {
        if (!page.ctrl)
            return ""
        var c = page.ctrl
        if (c.autoVersion === "latestSnapshot")
            return c.latestSnapshot !== "" ? ("最新快照：" + c.latestSnapshot) : "最新快照"
        if (c.autoVersion === "latestRelease")
            return c.latestRelease !== "" ? ("最新正式版：" + c.latestRelease) : "最新正式版"
        if (c.selectedVersionId !== "")
            return "手动选择：" + c.selectedVersionId
        return "尚未读取版本清单"
    }
    function autoSummaryText() {
        if (!page.ctrl)
            return ""
        var c = page.ctrl
        if (c.previewReady && c.installSummary && c.installSummary.summaryText)
            return c.installSummary.summaryText
        if (c.catalogError !== "" && c.catalogError !== undefined)
            return "无法读取版本清单：" + c.catalogError
        if (c.previewError !== "" && c.previewError !== undefined)
            return "无法读取版本详情：" + c.previewError
        if (c.previewGated === true)
            return "锁定下载源缺少这项元数据，请在右侧恢复。"
        if (c.selectedVersionId === "")
            return "选择版本后显示预计下载量与安装清单。"
        return "正在准备安装清单…"
    }
    function loaderFamilyIndex() {
        if (!page.ctrl)
            return 0
        var families = page.ctrl.loaderFamilies || []
        for (var i = 0; i < families.length; ++i) {
            if (families[i].key === page.ctrl.loaderFamily)
                return i
        }
        return 0
    }
    function loaderBuildIndex() {
        if (!page.ctrl)
            return 0
        var entries = page.currentLoaderEntries
        for (var i = 0; i < entries.length; ++i) {
            if (entries[i].build === page.ctrl.loaderBuild)
                return i
        }
        return entries.length > 0 ? 0 : -1
    }
    function optiFineOptions() {
        var list = [{ build: "", label: "不安装 OptiFine" }]
        if (page.ctrl) {
            var builds = page.ctrl.optiFineBuilds || []
            for (var i = 0; i < builds.length; ++i)
                list.push({ build: builds[i].build, label: builds[i].label || builds[i].displayName || builds[i].build })
        }
        return list
    }
    function optiFineIndex() {
        if (!page.ctrl)
            return 0
        var builds = page.ctrl.optiFineBuilds || []
        for (var i = 0; i < builds.length; ++i) {
            if (builds[i].build === page.ctrl.optiFineBuild)
                return i + 1
        }
        return 0
    }
    function javaRequirementText() {
        if (!page.ctrl || !page.ctrl.previewReady)
            return ""
        var info = page.ctrl.confirmation || {}
        if (info.javaText && info.javaText.length > 0)
            return info.javaText
        var p = page.ctrl.preview || {}
        if (p.javaDeclared === true)
            return "Java " + p.javaMajor + (p.javaComponent ? "（" + p.javaComponent + "）" : "")
        return "版本描述未声明 Java 要求，安装后需要手动指定运行时"
    }
    function optiFineCompatText() {
        if (!page.ctrl || !page.ctrl.optiFineEnabled)
            return ""
        var compat = page.ctrl.optiFineCompatibility || {}
        var label = compat.label || ""
        var reason = compat.reason || ""
        if (label === "" && reason === "")
            return ""
        return reason !== "" ? (label !== "" ? label + "：" + reason : reason) : label
    }
    function optiFineCompatOk() {
        if (!page.ctrl)
            return false
        var compat = page.ctrl.optiFineCompatibility || {}
        return compat.installable !== false
    }
    function optiFinePackageText() {
        if (!page.ctrl)
            return ""
        if (page.ctrl.optiFinePackageProblem !== "" && page.ctrl.optiFinePackageProblem !== undefined)
            return page.ctrl.optiFinePackageProblem
        return page.ctrl.optiFinePackageMessage || ""
    }
    function optiFinePackageHasProblem() {
        return page.ctrl ? (page.ctrl.optiFinePackageProblem || "") !== "" : false
    }

    // ---- 安装入口 ----
    function openInstallConfirm() {
        if (!page.ctrl || !page.ctrl.installReady)
            return
        installConfirmDialog.open()
    }
    function openProgress() {
        installProgressDialog.open()
    }

    Component.onCompleted: {
        if (page.ctrl) {
            // 首次访问下载页才读取版本清单（后续再进入沿用控制器里的状态，不重复加载）。
            if (!page.ctrl.catalogLoaded && !page.ctrl.catalogLoading)
                page.ctrl.loadCatalog()
            if (page.ctrl.versionModel)
                searchField.text = page.ctrl.versionModel.search || ""
        }
    }

    // 标签徽标（类型/最新标记）：只用 Kirigami.Theme 语义色。
    component TagBadge: Rectangle {
        id: badge
        property string label: ""
        property bool emphasized: false
        radius: Kirigami.Units.cornerRadius
        color: badge.emphasized ? Kirigami.Theme.highlightColor
                                : Kirigami.Theme.alternateBackgroundColor
        border.width: badge.emphasized ? 0 : 1
        border.color: Kirigami.Theme.disabledTextColor
        implicitWidth: badgeLabel.implicitWidth + Kirigami.Units.smallSpacing * 2
        implicitHeight: badgeLabel.implicitHeight + Kirigami.Units.smallSpacing * 0.8
        QQC2.Label {
            id: badgeLabel
            anchors.centerIn: parent
            text: badge.label
            color: badge.emphasized ? Kirigami.Theme.highlightedTextColor
                                    : Kirigami.Theme.textColor
            font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
        }
    }

    ColumnLayout {
        id: pageColumn
        width: page.availableWidth
        height: Math.max(page.availableHeight, implicitHeight)
        spacing: Kirigami.Units.largeSpacing

        // ================= 顶部：标题 + 搜索 + 下载源状态 + 进度入口 =================
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing

            Kirigami.Heading {
                objectName: "downloadHeading"
                level: 1
                text: "下载"
                color: Kirigami.Theme.textColor
            }
            Item { Layout.fillWidth: true }

            QQC2.TextField {
                id: searchField
                objectName: "searchField"
                Layout.fillWidth: true
                Layout.minimumWidth: Kirigami.Units.gridUnit * 5
                Layout.maximumWidth: Kirigami.Units.gridUnit * 16
                placeholderText: "搜索版本号"
                selectByMouse: true
                onTextChanged: page.applySearch(text)
            }
            QQC2.Button {
                objectName: "clearSearchButton"
                visible: searchField.text.length > 0
                flat: true
                icon.name: "edit-clear"
                implicitWidth: Kirigami.Units.gridUnit * 2
                onClicked: page.clearSearch()
            }
            QQC2.Button {
                objectName: "showProgressButton"
                visible: page.ctrl !== null && (page.installing || page.installState === "cancelled"
                                               || page.installState === "failed" || page.installState === "succeeded")
                text: page.installing ? "查看安装进度" : "查看安装结果"
                onClicked: page.openProgress()
            }
            Rectangle {
                id: sourcePill
                objectName: "sourceStatusPill"
                Layout.maximumWidth: page.availableWidth * 0.3
                radius: Kirigami.Units.cornerRadius
                color: Kirigami.Theme.alternateBackgroundColor
                border.width: 1
                border.color: Kirigami.Theme.disabledTextColor
                implicitWidth: sourceLabel.implicitWidth + Kirigami.Units.largeSpacing
                implicitHeight: sourceLabel.implicitHeight + Kirigami.Units.smallSpacing
                QQC2.Label {
                    id: sourceLabel
                    objectName: "sourceStatusLabel"
                    anchors.centerIn: parent
                    width: parent.width - Kirigami.Units.largeSpacing
                    wrapMode: Text.Wrap
                    text: page.sourceStatus
                    color: Kirigami.Theme.textColor
                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                }
            }
        }

        Shared.GameDirectoryBar { Layout.fillWidth: true }
        // ================= 自动安装 =================
        Kirigami.AbstractCard {
            objectName: "autoInstallCard"
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        level: 2
                        text: "自动安装"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        text: page.ctrl && !page.ctrl.autoVersion && page.ctrl.selectedVersionId
                              ? "安装手动选择的游戏版本" : "一键安装推荐版本"
                        color: Kirigami.Theme.textColor
                        elide: Text.ElideRight
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        text: "版本"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.ComboBox {
                        id: autoVersionCombo
                        objectName: "autoVersionCombo"
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 10
                        model: ["最新正式版", "最新快照"]
                        currentIndex: page.autoVersionIndex()
                        displayText: currentIndex < 0 ? page.autoVersionInfo() : currentText
                        enabled: page.ctrl !== null
                        onActivated: {
                            if (page.ctrl)
                                page.ctrl.setAutoVersion(currentIndex === 1 ? "latestSnapshot" : "latestRelease")
                        }
                    }
                    QQC2.Label {
                        objectName: "autoVersionInfoLabel"
                        visible: autoVersionCombo.currentIndex >= 0
                        Layout.fillWidth: true
                        text: page.autoVersionInfo()
                        color: Kirigami.Theme.textColor
                        elide: Text.ElideRight
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        text: "加载器"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.ComboBox {
                        id: autoLoaderCombo
                        objectName: "autoLoaderCombo"
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 13
                        model: page.ctrl ? page.ctrl.loaderFamilies : []
                        textRole: "name"
                        currentIndex: page.ctrl ? page.loaderFamilyIndex() : 0
                        enabled: page.ctrl !== null
                        onActivated: {
                            var families = page.ctrl ? (page.ctrl.loaderFamilies || []) : []
                            if (page.ctrl && currentIndex >= 0 && currentIndex < families.length)
                                page.ctrl.selectLoaderFamily(families[currentIndex].key)
                        }
                    }
                    QQC2.Label {
                        objectName: "autoLoaderStatusLabel"
                        Layout.fillWidth: true
                        text: page.loaderStatusText
                        color: page.loaderHasError ? Kirigami.Theme.negativeTextColor
                                                   : Kirigami.Theme.textColor
                        wrapMode: Text.Wrap
                        font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                    }
                    QQC2.Button {
                        objectName: "autoInstallButton"
                        text: "安装"
                        highlighted: true
                        enabled: page.ctrl !== null && page.ctrl.installReady === true
                        onClicked: page.openInstallConfirm()
                    }
                }

                QQC2.Label {
                    objectName: "autoSummaryLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Kirigami.Theme.textColor
                    text: page.autoSummaryText()
                }
                QQC2.Label {
                    objectName: "autoBlockedLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: page.ctrl !== null && page.ctrl.installReady !== true
                             && (page.ctrl.installBlockedReason || "") !== ""
                    color: Kirigami.Theme.negativeTextColor
                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                    text: page.ctrl && page.ctrl.installBlockedReason ? page.ctrl.installBlockedReason : ""
                }
            }
        }

        // 手动安装：窄窗口中版本列表和详情上下排列。
        GridLayout {
            columns: page.compact ? 1 : 2
            Layout.fillWidth: true
            Layout.fillHeight: true
            rowSpacing: Kirigami.Units.largeSpacing
            columnSpacing: Kirigami.Units.largeSpacing

            // ---- 左栏：版本分区列表 ----
            ColumnLayout {
                Layout.fillHeight: true
                Layout.fillWidth: page.compact
                Layout.preferredWidth: Kirigami.Units.gridUnit * 17
                Layout.preferredHeight: Kirigami.Units.gridUnit * 15
                Layout.minimumHeight: Kirigami.Units.gridUnit * 13
                Layout.maximumWidth: page.compact ? Infinity : Kirigami.Units.gridUnit * 19
                spacing: Kirigami.Units.smallSpacing

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        level: 2
                        text: "手动安装"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "versionCountLabel"
                        text: page.ctrl && page.ctrl.versionModel
                              ? ("共 " + page.ctrl.versionModel.versionCount + " 个版本") : ""
                        color: Kirigami.Theme.textColor
                        font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                    }
                }

                // 版本清单读取失败：原因 + 重试（已加载缓存时仍显示列表）。
                ColumnLayout {
                    objectName: "catalogErrorBox"
                    visible: page.catalogError !== ""
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        objectName: "catalogErrorLabel"
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.negativeTextColor
                        font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                        text: "无法读取版本清单：" + page.catalogError
                    }
                    QQC2.Button {
                        objectName: "catalogRetryButton"
                        text: "重试"
                        onClicked: if (page.ctrl) page.ctrl.loadCatalog()
                    }
                }

                Rectangle {
                    id: listContainer
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    radius: Kirigami.Units.cornerRadius
                    color: Kirigami.Theme.backgroundColor
                    border.width: 1
                    border.color: Kirigami.Theme.alternateBackgroundColor
                    clip: true

                    // 加载中
                    ColumnLayout {
                        anchors.centerIn: parent
                        visible: page.catalogBusy
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.BusyIndicator {
                            objectName: "catalogBusyIndicator"
                            Layout.alignment: Qt.AlignHCenter
                            running: page.catalogBusy
                            implicitWidth: Kirigami.Units.iconSizes.medium
                            implicitHeight: Kirigami.Units.iconSizes.medium
                        }
                        QQC2.Label {
                            Layout.alignment: Qt.AlignHCenter
                            text: "正在读取官方版本清单…"
                            color: Kirigami.Theme.textColor
                        }
                    }

                    // 空态：搜索无结果 / 清单为空
                    ColumnLayout {
                        objectName: "versionEmptyState"
                        anchors.centerIn: parent
                        width: Math.min(parent.width - Kirigami.Units.largeSpacing * 2,
                                        Kirigami.Units.gridUnit * 18)
                        visible: !page.catalogBusy && page.catalogLoaded && page.listEmpty
                        spacing: Kirigami.Units.smallSpacing
                        Kirigami.Icon {
                            Layout.alignment: Qt.AlignHCenter
                            source: page.catalogEmpty ? "dialog-warning" : "search"
                            implicitWidth: Kirigami.Units.iconSizes.large
                            implicitHeight: Kirigami.Units.iconSizes.large
                            color: Kirigami.Theme.disabledTextColor
                        }
                        QQC2.Label {
                            objectName: "emptyStateLabel"
                            Layout.alignment: Qt.AlignHCenter
                            text: page.catalogEmpty ? "版本清单为空" : "没有匹配的版本"
                            font.bold: true
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            visible: !page.catalogEmpty
                            text: "换个关键词，或清空搜索查看全部版本。"
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Button {
                            objectName: "emptyClearSearchButton"
                            Layout.alignment: Qt.AlignHCenter
                            visible: !page.catalogEmpty
                            text: "清空搜索"
                            onClicked: page.clearSearch()
                        }
                    }

                    // 版本列表（分区头 + 版本行）
                    ListView {
                        id: versionListView
                        objectName: "versionList"
                        anchors.fill: parent
                        clip: true
                        spacing: 0
                        visible: page.catalogLoaded && !page.listEmpty
                        model: page.versionModel
                        boundsBehavior: Flickable.StopAtBounds
                        QQC2.ScrollBar.vertical: QQC2.ScrollBar {
                            id: versionBar
                            objectName: "versionScrollBar"
                            policy: QQC2.ScrollBar.AsNeeded
                        }

                        delegate: Item {
                            id: rowDelegate
                            required property string type
                            required property string partition
                            required property string label
                            required property int count
                            required property bool expanded
                            required property string versionId
                            required property string tag
                            required property string releaseDate
                            required property bool isLatestRelease
                            required property bool isLatestSnapshot
                            readonly property bool isHeader: rowDelegate.type === "header"
                            readonly property bool selected: !rowDelegate.isHeader
                                                               && rowDelegate.versionId !== ""
                                                               && page.selectedId === rowDelegate.versionId
                            objectName: rowDelegate.isHeader
                                        ? "versionHeader_" + rowDelegate.partition
                                        : "versionRow_" + rowDelegate.versionId
                            width: Math.max(0, versionListView.width - versionBar.implicitWidth - Kirigami.Units.smallSpacing)
                            height: rowDelegate.isHeader ? Kirigami.Units.gridUnit * 2
                                                         : Kirigami.Units.gridUnit * 2.7
                            activeFocusOnTab: true
                            Keys.onReturnPressed: page.activateRow(rowDelegate)
                            Keys.onEnterPressed: page.activateRow(rowDelegate)
                            Keys.onSpacePressed: page.activateRow(rowDelegate)

                            HoverHandler { id: rowHover }
                            TapHandler {
                                onTapped: page.activateRow(rowDelegate)
                            }

                            // 键盘焦点环
                            Rectangle {
                                anchors.fill: parent
                                z: 2
                                radius: Kirigami.Units.cornerRadius
                                color: "transparent"
                                border.width: rowDelegate.activeFocus ? 1 : 0
                                border.color: Kirigami.Theme.highlightColor
                            }

                            // 分区头：折叠箭头 + 「正式版（N）」
                            Rectangle {
                                visible: rowDelegate.isHeader
                                anchors.fill: parent
                                radius: Kirigami.Units.cornerRadius
                                color: rowHover.hovered ? Kirigami.Theme.alternateBackgroundColor
                                                        : "transparent"
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Kirigami.Units.smallSpacing
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    Kirigami.Icon {
                                        source: rowDelegate.expanded ? "arrow-down" : "arrow-right"
                                        implicitWidth: Kirigami.Units.iconSizes.small
                                        implicitHeight: Kirigami.Units.iconSizes.small
                                        color: Kirigami.Theme.textColor
                                    }
                                    QQC2.Label {
                                        objectName: "versionHeaderLabel_" + rowDelegate.partition
                                        text: rowDelegate.label + "（" + rowDelegate.count + "）"
                                        font.bold: true
                                        color: Kirigami.Theme.textColor
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                }
                            }

                            // 版本行：版本号 + 类型标签 + 发布日期 + 最新标记
                            Rectangle {
                                visible: !rowDelegate.isHeader
                                anchors.fill: parent
                                anchors.leftMargin: Kirigami.Units.smallSpacing / 2
                                anchors.rightMargin: Kirigami.Units.smallSpacing / 2
                                radius: Kirigami.Units.cornerRadius
                                color: rowDelegate.selected ? Kirigami.Theme.highlightColor
                                       : (rowHover.hovered ? Kirigami.Theme.alternateBackgroundColor
                                                           : "transparent")
                                ColumnLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Kirigami.Units.smallSpacing
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: 0
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: Kirigami.Units.smallSpacing
                                        QQC2.Label {
                                            objectName: "versionRowLabel_" + rowDelegate.versionId
                                            Layout.fillWidth: true
                                            text: rowDelegate.versionId
                                            font.bold: true
                                            elide: Text.ElideRight
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.textColor
                                        }
                                        QQC2.Label {
                                            objectName: "versionTagLabel_" + rowDelegate.versionId
                                            text: rowDelegate.tag
                                            font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.textColor
                                        }
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: Kirigami.Units.smallSpacing
                                        QQC2.Label {
                                            objectName: "versionDateLabel_" + rowDelegate.versionId
                                            text: rowDelegate.releaseDate
                                            font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.textColor
                                        }
                                        QQC2.Label {
                                            objectName: "versionLatestLabel_" + rowDelegate.versionId
                                            visible: rowDelegate.isLatestRelease || rowDelegate.isLatestSnapshot
                                            text: rowDelegate.isLatestRelease ? "最新正式版" : "最新快照"
                                            font.bold: true
                                            font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.highlightColor
                                        }
                                        Item { Layout.fillWidth: true }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // ---- 右栏：版本详情（可滚动） ----
            QQC2.ScrollView {
                id: detailScroll
                objectName: "detailScroll"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 0
                Layout.preferredWidth: 1
                Layout.minimumHeight: page.compact ? details.implicitHeight : Kirigami.Units.gridUnit * 13
                Layout.preferredHeight: Layout.minimumHeight
                rightPadding: QQC2.ScrollBar.vertical.implicitWidth + Kirigami.Units.smallSpacing
                clip: true
                contentWidth: availableWidth
                QQC2.ScrollBar.vertical.policy: QQC2.ScrollBar.AsNeeded

                ColumnLayout {
                    id: details
                    width: detailScroll.availableWidth
                    spacing: Kirigami.Units.largeSpacing

                    // 未连接控制器
                    QQC2.Label {
                        visible: page.ctrl === null
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Kirigami.Theme.textColor
                        text: "未连接下载控制器（downloads 上下文属性）。"
                    }

                    // 未选版本：引导文案
                    ColumnLayout {
                        objectName: "detailEmptyState"
                        visible: page.ctrl !== null && page.selectedId === ""
                        Layout.fillWidth: true
                        Layout.topMargin: Kirigami.Units.gridUnit * 3
                        spacing: Kirigami.Units.smallSpacing
                        Kirigami.Icon {
                            Layout.alignment: Qt.AlignHCenter
                            source: "folder-download"
                            implicitWidth: Kirigami.Units.iconSizes.huge
                            implicitHeight: Kirigami.Units.iconSizes.huge
                            color: Kirigami.Theme.disabledTextColor
                        }
                        Kirigami.Heading {
                            Layout.alignment: Qt.AlignHCenter
                            level: 2
                            text: "选择一个版本"
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            objectName: "detailEmptyHint"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            color: Kirigami.Theme.textColor
                            text: "从左侧版本列表选择版本后，这里会显示 Java 要求、加载器与 OptiFine 选项，以及安装清单。"
                        }
                    }

                    // 选中版本后的详情
                    ColumnLayout {
                        objectName: "detailContent"
                        visible: page.ctrl !== null && page.selectedId !== ""
                        Layout.fillWidth: true
                        spacing: Kirigami.Units.largeSpacing

                        // 版本标题 + 类型/最新徽标 + 日期/分区
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                Kirigami.Heading {
                                    objectName: "detailVersionTitle"
                                    Layout.fillWidth: true
                                    level: 2
                                    text: page.selectedVersion.id || ""
                                    color: Kirigami.Theme.textColor
                                }
                                TagBadge {
                                    objectName: "detailTagBadge"
                                    label: page.selectedVersion.tag || ""
                                    emphasized: true
                                }
                                TagBadge {
                                    objectName: "detailLatestReleaseBadge"
                                    visible: page.selectedVersion.isLatestRelease === true
                                    label: "最新正式版"
                                }
                                TagBadge {
                                    objectName: "detailLatestSnapshotBadge"
                                    visible: page.selectedVersion.isLatestSnapshot === true
                                    label: "最新快照"
                                }
                            }
                            QQC2.Label {
                                objectName: "detailMetaLabel"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.textColor
                                text: "发布日期：" + (page.selectedVersion.releaseDate || "未知")
                                      + " · 分区：" + (page.selectedVersion.partition || "未知")
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    text: "Java 要求"
                                    font.bold: true
                                    color: Kirigami.Theme.textColor
                                }
                                QQC2.Label {
                                    objectName: "detailJavaLabel"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: Kirigami.Theme.textColor
                                    text: page.javaRequirementText()
                                }
                            }
                        }

                        // 预览加载中
                        RowLayout {
                            objectName: "previewLoadingRow"
                            visible: page.previewLoading
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            QQC2.BusyIndicator {
                                objectName: "previewBusyIndicator"
                                running: page.previewLoading
                                implicitWidth: Kirigami.Units.iconSizes.smallMedium
                                implicitHeight: Kirigami.Units.iconSizes.smallMedium
                            }
                            QQC2.Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: "正在读取版本详情与安装清单…"
                                color: Kirigami.Theme.textColor
                            }
                        }

                        // 锁定来源缺少元数据（gated）：说明 + 恢复入口
                        Kirigami.AbstractCard {
                            objectName: "previewGatedCard"
                            visible: !page.previewLoading && page.previewGated
                            Layout.fillWidth: true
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
                                    Kirigami.Heading {
                                        Layout.fillWidth: true
                                        level: 3
                                        text: "锁定下载源缺少这项元数据"
                                        color: Kirigami.Theme.textColor
                                    }
                                }
                                QQC2.Label {
                                    objectName: "previewGateErrorLabel"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: Kirigami.Theme.textColor
                                    text: page.ctrl ? (page.ctrl.previewGateError || "") : ""
                                }
                                QQC2.Label {
                                    objectName: "previewRecoveryLabel"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    visible: page.ctrl !== null && page.ctrl.previewRecovery.length > 0
                                    color: Kirigami.Theme.textColor
                                    text: page.ctrl ? page.ctrl.previewRecovery.join("\n") : ""
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Kirigami.Units.smallSpacing
                                    QQC2.Button {
                                        objectName: "retryPreviewButton"
                                        text: "重试"
                                        onClicked: if (page.ctrl) page.ctrl.retryPreviewMetadata()
                                    }
                                    QQC2.Button {
                                        objectName: "recoverMetadataButton"
                                        visible: page.ctrl !== null && page.ctrl.previewAllowMetadataSwitch === true
                                        text: "仅为元数据临时改用其他来源"
                                        highlighted: true
                                        onClicked: if (page.ctrl) page.ctrl.recoverMetadataSource()
                                    }
                                }
                            }
                        }

                        // 预览读取失败：原因 + 重试
                        Kirigami.AbstractCard {
                            objectName: "previewErrorCard"
                            visible: !page.previewLoading && !page.previewGated && page.previewError !== ""
                            Layout.fillWidth: true
                            contentItem: ColumnLayout {
                                spacing: Kirigami.Units.smallSpacing
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Kirigami.Units.smallSpacing
                                    Kirigami.Icon {
                                        source: "dialog-error"
                                        implicitWidth: Kirigami.Units.iconSizes.smallMedium
                                        implicitHeight: Kirigami.Units.iconSizes.smallMedium
                                        color: Kirigami.Theme.negativeTextColor
                                    }
                                    QQC2.Label {
                                        objectName: "previewErrorLabel"
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                        color: Kirigami.Theme.negativeTextColor
                                        text: "无法读取版本详情：" + page.previewError
                                    }
                                }
                                QQC2.Button {
                                    objectName: "retryPreviewErrorButton"
                                    text: "重试"
                                    onClicked: if (page.ctrl) page.ctrl.refreshPreview()
                                }
                            }
                        }

                        // 尚未就绪（非加载/非错误/非 gated）：短暂提示
                        QQC2.Label {
                            visible: !page.previewLoading && !page.previewGated && page.previewError === ""
                                     && !page.previewReady
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            color: Kirigami.Theme.textColor
                            text: "正在准备版本详情…"
                        }

                        // ---- 加载器族与构建 ----
                        ColumnLayout {
                            objectName: "loaderSection"
                            visible: page.previewReady
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                Kirigami.Heading {
                                    level: 3
                                    text: "模组加载器"
                                    color: Kirigami.Theme.textColor
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Label {
                                    objectName: "loaderStatusLabel"
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignRight
                                    wrapMode: Text.Wrap
                                    color: page.loaderHasError ? Kirigami.Theme.negativeTextColor
                                                               : Kirigami.Theme.textColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                    text: page.loaderStatusText
                                }
                            }
                            GridLayout {
                                columns: detailScroll.availableWidth < Kirigami.Units.gridUnit * 32 ? 2 : 4
                                Layout.fillWidth: true
                                columnSpacing: Kirigami.Units.smallSpacing
                                rowSpacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    text: "加载器族"
                                    color: Kirigami.Theme.textColor
                                }
                                QQC2.ComboBox {
                                    id: loaderFamilyCombo
                                    objectName: "loaderFamilyCombo"
                                    Layout.preferredWidth: Kirigami.Units.gridUnit * 12
                                    model: page.ctrl ? page.ctrl.loaderFamilies : []
                                    textRole: "name"
                                    currentIndex: page.ctrl ? page.loaderFamilyIndex() : 0
                                    enabled: page.ctrl !== null && page.ctrl.loadersLoading !== true
                                    onActivated: {
                                        var families = page.ctrl ? (page.ctrl.loaderFamilies || []) : []
                                        if (page.ctrl && currentIndex >= 0 && currentIndex < families.length)
                                            page.ctrl.selectLoaderFamily(families[currentIndex].key)
                                    }
                                }
                                QQC2.Label {
                                    text: "构建"
                                    color: Kirigami.Theme.textColor
                                }
                                QQC2.ComboBox {
                                    id: loaderBuildCombo
                                    objectName: "loaderBuildCombo"
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    model: page.currentLoaderEntries
                                    textRole: "label"
                                    currentIndex: page.ctrl ? page.loaderBuildIndex() : 0
                                    enabled: page.ctrl !== null && page.ctrl.loadersLoading !== true
                                    onActivated: {
                                        var entries = page.currentLoaderEntries
                                        if (page.ctrl && currentIndex >= 0 && currentIndex < entries.length)
                                            page.ctrl.selectLoaderBuild(entries[currentIndex].build)
                                    }
                                }
                            }
                            QQC2.Label {
                                objectName: "loaderErrorLabel"
                                visible: page.loaderHasError
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.negativeTextColor
                                text: page.ctrl ? (page.ctrl.loaderError || "") : ""
                            }
                        }

                        // ---- OptiFine（可选） ----
                        ColumnLayout {
                            objectName: "optiFineSection"
                            visible: page.previewReady
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                Kirigami.Heading {
                                    level: 3
                                    text: "OptiFine（可选）"
                                    color: Kirigami.Theme.textColor
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Label {
                                    objectName: "optiFineSummaryLabel"
                                    text: page.ctrl && page.ctrl.optiFineEnabled ? "已启用" : "不安装"
                                    color: Kirigami.Theme.textColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    text: "发行版"
                                    color: Kirigami.Theme.textColor
                                }
                                QQC2.ComboBox {
                                    id: optiFineCombo
                                    objectName: "optiFineCombo"
                                    Layout.fillWidth: true
                                    model: page.optiFineOptions()
                                    textRole: "label"
                                    currentIndex: page.ctrl ? page.optiFineIndex() : 0
                                    enabled: page.ctrl !== null && page.ctrl.optiFineLoading !== true
                                    onActivated: {
                                        var options = page.optiFineOptions()
                                        if (page.ctrl && currentIndex >= 0 && currentIndex < options.length)
                                            page.ctrl.selectOptiFine(options[currentIndex].build)
                                    }
                                }
                                QQC2.Button {
                                    objectName: "chooseOptiFinePackageButton"
                                    visible: page.ctrl !== null && page.ctrl.optiFineEnabled === true
                                    text: page.ctrl && (page.ctrl.optiFinePackagePath || "") !== ""
                                          ? "更换本地安装包…" : "选择本地安装包…"
                                    onClicked: optiFineFileDialog.open()
                                }
                            }
                            QQC2.Label {
                                objectName: "optiFineStatusLabel"
                                visible: page.ctrl !== null && (page.ctrl.optiFineStatus || "") !== ""
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.textColor
                                text: page.ctrl ? (page.ctrl.optiFineStatus || "") : ""
                            }
                            QQC2.Label {
                                objectName: "optiFineCompatLabel"
                                visible: page.ctrl !== null && page.ctrl.optiFineEnabled === true
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: page.optiFineCompatOk() ? Kirigami.Theme.positiveTextColor
                                                               : Kirigami.Theme.negativeTextColor
                                text: page.optiFineCompatText()
                            }
                            QQC2.Label {
                                objectName: "optiFinePackageLabel"
                                visible: page.ctrl !== null && page.optiFinePackageText() !== ""
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: page.optiFinePackageHasProblem() ? Kirigami.Theme.negativeTextColor
                                                                        : Kirigami.Theme.positiveTextColor
                                text: page.optiFinePackageText()
                            }
                            QQC2.Label {
                                objectName: "optiFineGuidanceLabel"
                                visible: page.ctrl !== null && page.ctrl.optiFineEnabled === true
                                         && page.ctrl.optiFinePackageReady !== true
                                         && (page.ctrl.optiFineGuidance || "") !== ""
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.textColor
                                text: page.ctrl ? (page.ctrl.optiFineGuidance || "") : ""
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                visible: page.ctrl !== null && page.ctrl.optiFineEnabled === true
                                         && (page.ctrl.optiFinePageUrl || "") !== ""
                                QQC2.Label {
                                    text: "官方下载页"
                                    color: Kirigami.Theme.textColor
                                }
                                QQC2.Label {
                                    objectName: "optiFinePageUrlLabel"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: Kirigami.Theme.highlightColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                    text: page.ctrl ? (page.ctrl.optiFinePageUrl || "") : ""
                                }
                                QQC2.Button {
                                    objectName: "clearOptiFinePackageButton"
                                    visible: page.ctrl !== null && (page.ctrl.optiFinePackagePath || "") !== ""
                                    text: "清除本地包"
                                    onClicked: if (page.ctrl) page.ctrl.clearOptiFinePackage()
                                }
                            }
                        }

                        // ---- 安装清单分组预览 + 底部操作 ----
                        ColumnLayout {
                            objectName: "manifestSection"
                            visible: page.previewReady
                            Layout.fillWidth: true
                            spacing: Kirigami.Units.smallSpacing

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                Kirigami.Heading {
                                    level: 3
                                    text: "安装清单"
                                    color: Kirigami.Theme.textColor
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Label {
                                    objectName: "manifestSummaryLabel"
                                    text: page.installSummary.summaryText || ""
                                    color: Kirigami.Theme.textColor
                                    font.bold: true
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: Text.AlignRight
                                    Layout.maximumWidth: Kirigami.Units.gridUnit * 24
                                }
                            }

                            QQC2.Label {
                                objectName: "unknownItemsLabel"
                                visible: page.installSummary.unknownItems > 0
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.textColor
                                text: "有 " + (page.installSummary.unknownItems || 0) + " 项大小未知，安装时会读取实际大小。"
                            }

                            Repeater {
                                model: page.ctrl ? (page.ctrl.installGroups || []) : []
                                delegate: Rectangle {
                                    id: groupCard
                                    required property var modelData
                                    objectName: "manifestGroup_" + groupCard.modelData.key
                                    Layout.fillWidth: true
                                    implicitHeight: groupColumn.implicitHeight + Kirigami.Units.smallSpacing * 2
                                    radius: Kirigami.Units.cornerRadius
                                    color: Kirigami.Theme.alternateBackgroundColor
                                    ColumnLayout {
                                        id: groupColumn
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.top: parent.top
                                        anchors.margins: Kirigami.Units.smallSpacing
                                        spacing: Kirigami.Units.smallSpacing / 2
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: Kirigami.Units.smallSpacing
                                            QQC2.Label {
                                                objectName: "manifestGroupTitle_" + groupCard.modelData.key
                                                Layout.fillWidth: true
                                                wrapMode: Text.Wrap
                                                text: groupCard.modelData.title || ""
                                                font.bold: true
                                                color: Kirigami.Theme.textColor
                                            }
                                            QQC2.Label {
                                                text: (groupCard.modelData.count || 0) + " 项"
                                                color: Kirigami.Theme.textColor
                                                font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                            }
                                        }
                                        QQC2.Label {
                                            Layout.fillWidth: true
                                            wrapMode: Text.Wrap
                                            visible: (groupCard.modelData.description || "") !== ""
                                            text: groupCard.modelData.description || ""
                                            color: Kirigami.Theme.textColor
                                            font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                        }
                                        Repeater {
                                            model: groupCard.modelData.items || []
                                            delegate: ColumnLayout {
                                                id: itemRow
                                                required property var modelData
                                                Layout.fillWidth: true
                                                spacing: 0
                                                RowLayout {
                                                    Layout.fillWidth: true
                                                    spacing: Kirigami.Units.smallSpacing
                                                    QQC2.Label {
                                                        objectName: "manifestItemName_" + (itemRow.modelData.key || "")
                                                        text: itemRow.modelData.name || ""
                                                        color: Kirigami.Theme.textColor
                                                        font.bold: true
                                                        font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                                    }
                                                    Item { Layout.fillWidth: true }
                                                    QQC2.Label {
                                                        text: itemRow.modelData.summaryText || ""
                                                        color: Kirigami.Theme.textColor
                                                        font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                                        horizontalAlignment: Text.AlignRight
                                                    }
                                                }
                                                QQC2.Label {
                                                    Layout.fillWidth: true
                                                    wrapMode: Text.Wrap
                                                    text: itemRow.modelData.description || ""
                                                    color: Kirigami.Theme.textColor
                                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            QQC2.Label {
                                objectName: "installBlockedLabel"
                                visible: page.ctrl !== null && page.ctrl.installReady !== true
                                         && (page.ctrl.installBlockedReason || "") !== ""
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.negativeTextColor
                                text: page.ctrl && page.ctrl.installBlockedReason ? page.ctrl.installBlockedReason : ""
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Button {
                                    objectName: "refreshManifestButton"
                                    text: "刷新清单"
                                    enabled: page.ctrl !== null && page.ctrl.installing !== true
                                    onClicked: if (page.ctrl) page.ctrl.refreshPreview()
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Button {
                                    objectName: "installButton"
                                    text: "安装"
                                    highlighted: true
                                    enabled: page.ctrl !== null && page.ctrl.installReady === true
                                    onClicked: page.openInstallConfirm()
                                }
                            }
                        }
                    }
                }
            }
        }

        // ================= 其他下载（占位：模组/整合包/资源包/光影包） ==================
        ColumnLayout {
            objectName: "otherDownloadsSection"
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            RowLayout {
                Layout.fillWidth: true
                spacing: Kirigami.Units.smallSpacing
                Kirigami.Heading {
                    level: 2
                    text: "其他下载"
                    color: Kirigami.Theme.textColor
                }
                Item { Layout.fillWidth: true }
                QQC2.Label {
                    text: "模组前往模组页；整合包可导入 .mrpack / .zip / .lqj；资源包与光影包即将提供"
                    color: Kirigami.Theme.textColor
                    elide: Text.ElideRight
                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                }
            }
            GridLayout {
                columns: page.compact ? 2 : 4
                Layout.fillWidth: true
                columnSpacing: Kirigami.Units.smallSpacing
                rowSpacing: Kirigami.Units.smallSpacing
                Repeater {
                    model: [
                        { key: "mods", name: "模组", icon: "plugins", hint: "前往模组页", active: true },
                        { key: "modpacks", name: "整合包", icon: "package-x-generic", hint: "导入整合包", active: true },
                        { key: "resourcepacks", name: "资源包", icon: "folder", hint: "即将提供", active: false },
                        { key: "shaders", name: "光影包", icon: "video-display", hint: "即将提供", active: false }
                    ]
                    delegate: Rectangle {
                        id: otherCard
                        required property var modelData
                        objectName: "otherDownload_" + otherCard.modelData.key
                        Layout.fillWidth: true
                        Layout.preferredHeight: Kirigami.Units.gridUnit * 4
                        radius: Kirigami.Units.cornerRadius
                        color: otherCard.modelData.active && otherHover.hovered
                               ? Kirigami.Theme.highlightColor
                               : Kirigami.Theme.alternateBackgroundColor
                        border.width: 1
                        border.color: Kirigami.Theme.disabledTextColor
                        HoverHandler {
                            id: otherHover
                            enabled: otherCard.modelData.active === true
                        }
                        TapHandler {
                            enabled: otherCard.modelData.active === true
                            onTapped: {
                                if (otherCard.modelData.key === "modpacks") {
                                    page.openPackImport()
                                    return
                                }
                                if (page.appController)
                                    page.appController.navigate("mods")
                            }
                        }
                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: Kirigami.Units.smallSpacing
                            spacing: Kirigami.Units.smallSpacing
                            Kirigami.Icon {
                                source: otherCard.modelData.icon
                                implicitWidth: Kirigami.Units.iconSizes.medium
                                implicitHeight: Kirigami.Units.iconSizes.medium
                                color: otherCard.modelData.active && otherHover.hovered
                                       ? Kirigami.Theme.highlightedTextColor
                                       : Kirigami.Theme.highlightColor
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0
                                QQC2.Label {
                                    objectName: "otherDownloadName_" + otherCard.modelData.key
                                    Layout.fillWidth: true
                                    text: otherCard.modelData.name
                                    font.bold: true
                                    elide: Text.ElideRight
                                    color: otherCard.modelData.active && otherHover.hovered
                                           ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                }
                                QQC2.Label {
                                    objectName: "otherDownloadHint_" + otherCard.modelData.key
                                    Layout.fillWidth: true
                                    text: otherCard.modelData.hint
                                    elide: Text.ElideRight
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                    color: otherCard.modelData.active && otherHover.hovered
                                           ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 选择 OptiFine 本地安装包（文件路径交给控制器校验；校验结果见 optiFinePackageMessage/Problem）。
    FileDialog {
        id: optiFineFileDialog
        title: "选择 OptiFine 本地安装包"
        fileMode: FileDialog.OpenFile
        nameFilters: ["OptiFine 安装包 (*.jar)", "所有文件 (*)"]
        onAccepted: {
            if (page.ctrl)
                page.ctrl.selectOptiFinePackage(page.localPath(selectedFile))
        }
    }

    // 窗口关闭后卸载界面。安装、进度与重试数据由控制器持有。
    component InstallPopupLoader: Loader {
        id: popupLoader
        required property url dialogSource
        readonly property QQC2.Dialog popup: item as QQC2.Dialog
        active: false
        function open() {
            if (popup) {
                popup.open()
                return
            }
            setSource(dialogSource, { controller: page.ctrl })
            active = true
        }
        onLoaded: (item as QQC2.Dialog).open()
        function releaseClosed() {
            if (popup && !popup.visible) active = false
        }
        Connections {
            target: popupLoader.item
            function onClosed() { Qt.callLater(popupLoader.releaseClosed) }
        }
    }
    InstallPopupLoader {
        id: installConfirmDialog
        dialogSource: "../dialogs/InstallConfirmDialog.qml"
        Connections {
            target: installConfirmDialog.item
            function onInstallRequested() { page.openProgress() }
        }
    }
    InstallPopupLoader {
        id: installProgressDialog
        dialogSource: "../dialogs/InstallProgressDialog.qml"
        Connections {
            target: installProgressDialog.item
            function onLaunchRequested() {
                // 离开页面会销毁对话框，等到按钮处理完成后再跳转。
                if (page.appController) Qt.callLater(page.appController.navigate, "home")
            }
        }
    }
}
