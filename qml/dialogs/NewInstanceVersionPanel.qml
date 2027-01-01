pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "../Format.js" as Format

// 新建实例窗口「自定义」页：搜索 / 类型过滤（默认正式版）/ 版本表（版本、发布时间、类型）
// + 加载器族与构建选择。只读绑定 DownloadController（父窗口传入 creator）并调用其 Q_INVOKABLE；
// 安装、取消、重试统一由父窗口驱动 packs 控制器，本组件在安装期间只禁用交互。
Item {
    id: panel
    objectName: "newInstanceVersionPanel"

    // 父窗口注入的 DownloadController（独立 creator 控制器）。
    property var controller: null
    // 父窗口的忙碌状态（安装中 / 游戏目录归并中）：禁用页面交互。
    property bool busy: false

    readonly property var versionModel: panel.controller ? panel.controller.versionModel : null
    readonly property var selectedVersion: panel.controller && panel.controller.selectedVersionId !== ""
                                                ? panel.controller.selectedVersion : ({})
    readonly property bool previewReady: panel.controller ? panel.controller.previewReady === true : false
    readonly property bool previewLoading: panel.controller ? panel.controller.previewLoading === true : false
    readonly property string previewError: panel.controller ? (panel.controller.previewError || "") : ""
    readonly property bool previewGated: panel.controller ? panel.controller.previewGated === true : false
    readonly property bool previewAllowSwitch: panel.controller ? panel.controller.previewAllowMetadataSwitch === true : false
    readonly property bool catalogLoading: panel.controller ? panel.controller.catalogLoading === true : false
    readonly property bool catalogLoaded: panel.controller ? panel.controller.catalogLoaded === true : false
    readonly property string catalogError: panel.controller ? (panel.controller.catalogError || "") : ""
    readonly property bool catalogEmpty: panel.controller ? panel.controller.catalogEmpty === true : false
    readonly property bool installing: panel.controller ? panel.controller.installing === true : false
    readonly property bool locked: panel.busy || panel.installing

    readonly property var families: panel.controller ? (panel.controller.loaderFamilies || []) : []
    readonly property string loaderFamily: panel.controller ? (panel.controller.loaderFamily || "") : ""
    readonly property var currentLoaderFamily: {
        for (var i = 0; i < panel.families.length; ++i) {
            if (panel.families[i].key === panel.loaderFamily)
                return panel.families[i]
        }
        return null
    }
    readonly property var loaderEntries: panel.currentLoaderFamily ? (panel.currentLoaderFamily.entries || []) : []
    readonly property string loaderBuild: panel.controller ? (panel.controller.loaderBuild || "") : ""
    readonly property bool loadersLoading: panel.controller ? panel.controller.loadersLoading === true : false
    readonly property string loaderStatusText: {
        if (!panel.controller)
            return ""
        if (panel.currentLoaderFamily) {
            var familyError = panel.currentLoaderFamily.error || ""
            if (familyError !== "")
                return familyError
            var familyStatus = panel.currentLoaderFamily.status || ""
            var controllerStatus = panel.controller.loaderStatus || ""
            if (familyStatus !== "" && controllerStatus !== "" && controllerStatus !== familyStatus)
                return Format.formatArgs(qsTrId("download.newInstanceVersion.loaderStatus.both"), [familyStatus, controllerStatus])
            if (familyStatus !== "")
                return familyStatus
        }
        return panel.controller.loaderStatus || ""
    }
    readonly property bool loaderHasError: {
        if (!panel.controller)
            return false
        if (panel.currentLoaderFamily && (panel.currentLoaderFamily.error || "") !== "")
            return true
        return (panel.controller.loaderError || "") !== ""
    }

    // 类型过滤：默认正式版；全部 = 清空过滤。搜索期间版本模型忽略过滤（覆盖全部类型）。
    readonly property var filterOptions: [
        { key: "release", label: qsTrId("download.newInstanceVersion.filter.release") },
        { key: "snapshot", label: qsTrId("download.newInstanceVersion.filter.snapshot") },
        { key: "beta", label: qsTrId("download.newInstanceVersion.filter.beta") },
        { key: "alpha", label: qsTrId("download.newInstanceVersion.filter.alpha") },
        { key: "aprilfools", label: qsTrId("download.newInstanceVersion.filter.aprilfools") },
        { key: "experimental", label: qsTrId("download.newInstanceVersion.filter.experimental") },
        { key: "all", label: qsTrId("download.newInstanceVersion.filter.all") }
    ]
    readonly property string activeFilter: {
        if (!panel.versionModel)
            return "all"
        var keys = panel.versionModel.typeFilter || []
        if (keys.length === 0)
            return "all"
        if (keys.length === 1)
            return keys[0]
        return ""
    }
    readonly property bool searchActive: panel.versionModel ? panel.versionModel.searchActive === true : false
    readonly property bool listEmpty: panel.versionModel ? panel.versionModel.empty === true : true
    readonly property string searchText: panel.versionModel ? (panel.versionModel.search || "") : ""
    readonly property bool searchBypassesFilter: panel.searchActive && panel.activeFilter !== "all"

    readonly property real dateColumnWidth: Kirigami.Units.gridUnit * 6.5
    readonly property real tagColumnWidth: Kirigami.Units.gridUnit * 5.5
    readonly property int rowHeight: Math.round(Kirigami.Units.gridUnit * 2.1)
    readonly property int headerHeight: Math.round(Kirigami.Units.gridUnit * 1.9)

    // 类型过滤键 → 当前语言的显示名（供搜索提示与无障碍文案复用；未知键原样返回）。
    function filterLabel(key) {
        for (var i = 0; i < panel.filterOptions.length; ++i) {
            if (panel.filterOptions[i].key === key)
                return panel.filterOptions[i].label
        }
        return key
    }

    function applyFilter(key) {
        if (!panel.versionModel)
            return
        if (!key || key === "all")
            panel.versionModel.setTypeFilter([])
        else
            panel.versionModel.setTypeFilter([key])
    }

    // 打开/切回本页时由父窗口调用：确保默认过滤为正式版并清空旧搜索。
    function prepare() {
        if (!panel.versionModel)
            return
        if (searchField.text.length > 0) {
            searchField.text = ""
            panel.versionModel.setSearch("")
        }
        if (panel.activeFilter !== "release")
            panel.versionModel.setTypeFilter(["release"])
    }

    // 清空搜索并恢复所选过滤（重建列表后保持过滤状态）。
    function clearSearch() {
        searchField.text = ""
        if (panel.versionModel)
            panel.versionModel.setSearch("")
    }

    function refreshCatalog() {
        panel.clearSearch()
        if (panel.controller)
            panel.controller.refresh()
        else if (panel.versionModel)
            panel.versionModel.setTypeFilter(["release"])
    }

    function familyIndex() {
        if (!panel.controller)
            return 0
        var list = panel.families
        for (var i = 0; i < list.length; ++i) {
            if (list[i].key === panel.loaderFamily)
                return i
        }
        return list.length > 0 ? 0 : -1
    }

    function buildIndex() {
        if (!panel.controller)
            return 0
        var entries = panel.loaderEntries
        for (var i = 0; i < entries.length; ++i) {
            if (entries[i].build === panel.loaderBuild)
                return i
        }
        return entries.length > 0 ? 0 : -1
    }

    function chooseFamily(index) {
        var list = panel.families
        if (panel.controller && !panel.locked && index >= 0 && index < list.length)
            panel.controller.selectLoaderFamily(list[index].key)
    }

    function chooseBuild(index) {
        var list = panel.loaderEntries
        if (panel.controller && !panel.locked && index >= 0 && index < list.length)
            panel.controller.selectLoaderBuild(list[index].build)
    }

    function chooseVersion(id) {
        if (!panel.locked && panel.controller && id)
            panel.controller.selectVersion(id)
    }

    // 已选版本与安装清单就绪情况；返回 { text, level }，level: neutral / negative / positive。
    function installStatus() {
        if (!panel.controller)
            return { text: "", level: "neutral" }
        if (panel.controller.selectedVersionId === "")
            return { text: qsTrId("download.newInstanceVersion.status.selectVersion"), level: "neutral" }
        if (panel.previewLoading)
            return { text: qsTrId("download.auto.preparingManifest"), level: "neutral" }
        if (panel.previewError !== "")
            return { text: qsTrId("download.common.previewReadFailed").arg(panel.previewError), level: "negative" }
        if (panel.previewGated)
            return { text: qsTrId("download.newInstanceVersion.status.gated"), level: "negative" }
        if (!panel.controller.installReady) {
            var reason = panel.controller.installBlockedReason || ""
            return { text: reason !== "" ? reason : qsTrId("download.newInstanceVersion.status.notReady"), level: "negative" }
        }
        var summary = panel.controller.installSummary || {}
        return { text: summary.summaryText || qsTrId("download.newInstanceVersion.status.ready"), level: "positive" }
    }
    readonly property var installState: panel.installStatus()

    ColumnLayout {
        anchors.fill: parent
        spacing: Kirigami.Units.smallSpacing

        // ---- 搜索 + 刷新 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.TextField {
                id: searchField
                objectName: "newInstanceVersionSearch"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                enabled: !panel.locked
                placeholderText: qsTrId("download.newInstanceVersion.search.placeholder")
                Accessible.name: qsTrId("download.newInstanceVersion.search.a11y")
                selectByMouse: true
                onTextEdited: if (panel.versionModel) panel.versionModel.setSearch(text)
                onAccepted: if (panel.versionModel && panel.versionModel.rowCount() > 0) {
                    // 回车跳到第一个可见版本并选中。
                    for (var i = 0; i < panel.versionModel.rowCount(); ++i) {
                        var row = panel.versionModel.get(i)
                        if (row.type === "version" && row.versionId) {
                            panel.chooseVersion(row.versionId)
                            break
                        }
                    }
                }
            }
            QQC2.Button {
                objectName: "newInstanceRefreshButton"
                text: qsTrId("download.newInstanceVersion.refresh")
                icon.name: "view-refresh"
                enabled: !panel.locked && !panel.catalogLoading && panel.controller !== null
                Accessible.name: qsTrId("download.newInstanceVersion.refresh.a11y")
                onClicked: panel.refreshCatalog()
            }
        }

        // ---- 类型过滤 ----
        Flow {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Repeater {
                model: panel.filterOptions
                delegate: QQC2.Button {
                    id: filterButton
                    required property var modelData
                    objectName: "newInstanceFilter_" + filterButton.modelData.key
                    text: filterButton.modelData.label
                    highlighted: panel.activeFilter === filterButton.modelData.key
                    enabled: !panel.locked
                    checkable: false
                    Accessible.name: qsTrId("download.newInstanceVersion.filter.a11y").arg(filterButton.modelData.label)
                    onClicked: panel.applyFilter(filterButton.modelData.key)
                }
            }
        }
        QQC2.Label {
            objectName: "newInstanceSearchHint"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: panel.searchBypassesFilter
            text: qsTrId("download.newInstanceVersion.searchHint").arg(panel.filterLabel(panel.activeFilter))
            color: Kirigami.Theme.neutralTextColor
            font.pointSize: Kirigami.Theme.smallFont.pointSize
        }

        // ---- 版本表：表头 + 虚拟化列表 ----
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: Kirigami.Units.gridUnit * 8
            color: Kirigami.Theme.alternateBackgroundColor
            radius: Kirigami.Units.cornerRadius
            clip: true

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: Kirigami.Units.smallSpacing
                spacing: 0

                // 列头（与版本行同一列宽；右侧预留滚动条宽度）。
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: panel.headerHeight
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: qsTrId("download.common.version")
                        font.bold: true
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.Label {
                        Layout.preferredWidth: panel.dateColumnWidth
                        horizontalAlignment: Text.AlignRight
                        text: qsTrId("download.newInstanceVersion.column.date")
                        font.bold: true
                        color: Kirigami.Theme.neutralTextColor
                    }
                    QQC2.Label {
                        Layout.preferredWidth: panel.tagColumnWidth
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTrId("download.newInstanceVersion.column.type")
                        font.bold: true
                        color: Kirigami.Theme.neutralTextColor
                    }
                    Item {
                        Layout.preferredWidth: listScrollBar.implicitWidth
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    ListView {
                        id: versionListView
                        objectName: "newInstanceVersionList"
                        anchors.fill: parent
                        clip: true
                        spacing: 0
                        visible: panel.catalogLoaded && !panel.listEmpty
                        model: panel.versionModel
                        boundsBehavior: Flickable.StopAtBounds
                        focus: true
                        activeFocusOnTab: true
                        keyNavigationEnabled: true
                        Accessible.name: qsTrId("download.newInstanceVersion.list.a11y")
                        QQC2.ScrollBar.vertical: QQC2.ScrollBar {
                            id: listScrollBar
                            objectName: "newInstanceVersionScrollBar"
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
                            readonly property bool selected: !rowDelegate.isHeader && panel.controller !== null
                                                             && panel.controller.selectedVersionId === rowDelegate.versionId
                            readonly property string accessibleText: rowDelegate.isHeader
                                ? Format.formatArgs(qsTrId("download.newInstanceVersion.a11y.header"), [rowDelegate.label, rowDelegate.count, rowDelegate.expanded ? qsTrId("download.common.expanded") : qsTrId("download.common.collapsed")])
                                : (rowDelegate.isLatestRelease && rowDelegate.isLatestSnapshot
                                   ? Format.formatArgs(qsTrId("download.newInstanceVersion.a11y.rowLatestBoth"), [rowDelegate.versionId, rowDelegate.tag, rowDelegate.releaseDate])
                                   : rowDelegate.isLatestRelease
                                     ? Format.formatArgs(qsTrId("download.newInstanceVersion.a11y.rowLatestRelease"), [rowDelegate.versionId, rowDelegate.tag, rowDelegate.releaseDate])
                                     : rowDelegate.isLatestSnapshot
                                       ? Format.formatArgs(qsTrId("download.newInstanceVersion.a11y.rowLatestSnapshot"), [rowDelegate.versionId, rowDelegate.tag, rowDelegate.releaseDate])
                                       : Format.formatArgs(qsTrId("download.newInstanceVersion.a11y.rowPlain"), [rowDelegate.versionId, rowDelegate.tag, rowDelegate.releaseDate]))
                            width: Math.max(0, versionListView.width - listScrollBar.implicitWidth - Kirigami.Units.smallSpacing)
                            height: rowDelegate.isHeader ? panel.headerHeight : panel.rowHeight
                            Accessible.role: rowDelegate.isHeader ? Accessible.Button : Accessible.ListItem
                            Accessible.name: rowDelegate.accessibleText
                            Accessible.selected: rowDelegate.selected
                            Accessible.onPressAction: {
                                if (rowDelegate.isHeader) {
                                    if (panel.versionModel) panel.versionModel.toggleSection(rowDelegate.partition)
                                } else {
                                    panel.chooseVersion(rowDelegate.versionId)
                                }
                            }

                            // 分区头：展开/折叠分区（过滤或搜索期间仅影响本次临时展开）。
                            Rectangle {
                                anchors.fill: parent
                                visible: rowDelegate.isHeader
                                radius: Kirigami.Units.smallSpacing
                                color: headerHover.hovered ? Kirigami.Theme.backgroundColor : "transparent"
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
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        text: Format.formatArgs(qsTrId("download.common.groupCount"), [rowDelegate.label, rowDelegate.count])
                                        font.bold: true
                                        elide: Text.ElideRight
                                        color: Kirigami.Theme.textColor
                                    }
                                }
                                HoverHandler { id: headerHover }
                                TapHandler {
                                    onTapped: if (panel.versionModel) panel.versionModel.toggleSection(rowDelegate.partition)
                                }
                            }

                            // 版本行：版本号 + 最新标记 | 发布时间 | 类型标签。
                            Rectangle {
                                anchors.fill: parent
                                visible: !rowDelegate.isHeader
                                radius: Kirigami.Units.smallSpacing
                                color: rowDelegate.selected
                                       ? Kirigami.Theme.highlightColor
                                       : (rowHover.hovered ? Kirigami.Theme.backgroundColor : "transparent")
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: Kirigami.Units.smallSpacing
                                    anchors.rightMargin: Kirigami.Units.smallSpacing
                                    spacing: Kirigami.Units.smallSpacing
                                    RowLayout {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: Kirigami.Units.smallSpacing
                                        QQC2.Label {
                                            objectName: "newInstanceVersion_" + rowDelegate.versionId
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            text: rowDelegate.versionId
                                            elide: Text.ElideRight
                                            font.bold: true
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.textColor
                                        }
                                        QQC2.Label {
                                            visible: rowDelegate.isLatestRelease
                                            text: qsTrId("download.common.latestRelease")
                                            font.pointSize: Kirigami.Theme.smallFont.pointSize
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.positiveTextColor
                                        }
                                        QQC2.Label {
                                            visible: rowDelegate.isLatestSnapshot
                                            text: qsTrId("download.common.latestSnapshot")
                                            font.pointSize: Kirigami.Theme.smallFont.pointSize
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.neutralTextColor
                                        }
                                    }
                                    QQC2.Label {
                                        objectName: "newInstanceDate_" + rowDelegate.versionId
                                        Layout.preferredWidth: panel.dateColumnWidth
                                        horizontalAlignment: Text.AlignRight
                                        text: rowDelegate.releaseDate
                                        elide: Text.ElideRight
                                        color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                    : Kirigami.Theme.neutralTextColor
                                    }
                                    Rectangle {
                                        Layout.preferredWidth: panel.tagColumnWidth
                                        implicitHeight: Kirigami.Units.gridUnit * 1.5
                                        radius: Kirigami.Units.smallSpacing
                                        color: "transparent"
                                        border.width: 1
                                        border.color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                          : Kirigami.Theme.disabledTextColor
                                        QQC2.Label {
                                            objectName: "newInstanceTag_" + rowDelegate.versionId
                                            anchors.centerIn: parent
                                            text: rowDelegate.tag
                                            font.pointSize: Kirigami.Theme.smallFont.pointSize
                                            color: rowDelegate.selected ? Kirigami.Theme.highlightedTextColor
                                                                        : Kirigami.Theme.textColor
                                        }
                                    }
                                }
                                HoverHandler { id: rowHover }
                                TapHandler { onTapped: panel.chooseVersion(rowDelegate.versionId) }
                            }
                        }
                    }

                    // 状态覆盖层：加载中 / 错误 / 空清单 / 搜索或过滤无结果。
                    ColumnLayout {
                        anchors.centerIn: parent
                        width: Math.min(parent.width - Kirigami.Units.gridUnit * 2, Kirigami.Units.gridUnit * 24)
                        spacing: Kirigami.Units.smallSpacing
                        visible: !panel.catalogLoaded || panel.listEmpty

                        QQC2.BusyIndicator {
                            Layout.alignment: Qt.AlignHCenter
                            visible: panel.catalogLoading && !panel.catalogLoaded
                            running: visible
                            implicitWidth: Kirigami.Units.iconSizes.large
                            implicitHeight: Kirigami.Units.iconSizes.large
                        }
                        QQC2.Label {
                            objectName: "newInstanceCatalogStatus"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            text: {
                                if (panel.catalogLoading && !panel.catalogLoaded)
                                    return qsTrId("download.common.readingCatalog")
                                if (panel.catalogError !== "" && !panel.catalogLoaded)
                                    return qsTrId("download.common.catalogReadFailed").arg(panel.catalogError)
                                if (panel.catalogEmpty)
                                    return qsTrId("download.newInstanceVersion.catalog.empty")
                                if (panel.searchActive)
                                    return qsTrId("download.common.noMatchingVersionFor").arg(panel.searchText)
                                return qsTrId("download.newInstanceVersion.catalog.noTypeVersions")
                            }
                            color: panel.catalogError !== "" && !panel.catalogLoaded
                                   ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.textColor
                        }
                        RowLayout {
                            Layout.alignment: Qt.AlignHCenter
                            spacing: Kirigami.Units.smallSpacing
                            QQC2.Button {
                                objectName: "newInstanceCatalogRetryButton"
                                visible: !panel.catalogLoading && panel.catalogError !== "" && !panel.catalogLoaded
                                text: qsTrId("download.common.retry")
                                onClicked: if (panel.controller) panel.controller.loadCatalog()
                            }
                            QQC2.Button {
                                objectName: "newInstanceClearSearchButton"
                                visible: panel.catalogLoaded && !panel.catalogEmpty && panel.searchActive
                                text: qsTrId("download.common.clearSearch")
                                onClicked: panel.clearSearch()
                            }
                            QQC2.Button {
                                objectName: "newInstanceShowAllButton"
                                visible: panel.catalogLoaded && !panel.catalogEmpty && !panel.searchActive
                                text: qsTrId("download.newInstanceVersion.showAll")
                                onClicked: panel.applyFilter("all")
                            }
                        }
                    }
                }
            }
        }

        // ---- 加载器族 / 构建选择 ----
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            QQC2.Label {
                text: qsTrId("download.common.modLoader")
                font.bold: true
                color: Kirigami.Theme.textColor
            }
            QQC2.ComboBox {
                id: familyCombo
                objectName: "newInstanceLoaderFamilyCombo"
                Layout.preferredWidth: Kirigami.Units.gridUnit * 10
                Layout.minimumWidth: Kirigami.Units.gridUnit * 8
                enabled: !panel.locked && panel.families.length > 0
                model: panel.families
                textRole: "name"
                currentIndex: panel.controller ? panel.familyIndex() : 0
                Accessible.name: qsTrId("download.common.modLoader")
                onActivated: function(index) { panel.chooseFamily(index) }
            }
            QQC2.Label {
                text: qsTrId("download.common.build")
                font.bold: true
                color: Kirigami.Theme.textColor
            }
            QQC2.ComboBox {
                id: buildCombo
                objectName: "newInstanceLoaderBuildCombo"
                Layout.fillWidth: true
                Layout.minimumWidth: Kirigami.Units.gridUnit * 8
                enabled: !panel.locked && panel.loaderEntries.length > 0
                model: panel.loaderEntries
                textRole: "label"
                currentIndex: panel.controller ? panel.buildIndex() : 0
                Accessible.name: qsTrId("download.newInstanceVersion.build.a11y")
                onActivated: function(index) { panel.chooseBuild(index) }
            }
            QQC2.BusyIndicator {
                Layout.preferredWidth: Kirigami.Units.iconSizes.smallMedium
                Layout.preferredHeight: Kirigami.Units.iconSizes.smallMedium
                visible: panel.previewLoading || panel.loadersLoading
                running: visible
            }
        }
        QQC2.Label {
            objectName: "newInstanceLoaderStatus"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: text.length > 0
            text: panel.loaderStatusText
            color: panel.loaderHasError ? Kirigami.Theme.negativeTextColor : Kirigami.Theme.neutralTextColor
            font.pointSize: Kirigami.Theme.smallFont.pointSize
        }

        // 锁定来源缺元数据时的恢复入口（与下载页一致：重试 / 仅元数据临时换源）。
        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            visible: !panel.previewLoading && panel.previewGated
            QQC2.Button {
                objectName: "newInstancePreviewRetryButton"
                text: qsTrId("download.newInstanceVersion.retryRead")
                onClicked: if (panel.controller) panel.controller.retryPreviewMetadata()
            }
            QQC2.Button {
                objectName: "newInstancePreviewRecoverButton"
                visible: panel.previewAllowSwitch
                text: qsTrId("download.common.recoverMetadata")
                highlighted: true
                onClicked: if (panel.controller) panel.controller.recoverMetadataSource()
            }
        }

        // 已选版本 / 安装清单就绪状态（父窗口底部状态栏也使用）。
        QQC2.Label {
            objectName: "newInstanceInstallHint"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: text.length > 0
            text: panel.installState.text
            color: panel.installState.level === "negative" ? Kirigami.Theme.negativeTextColor
                   : (panel.installState.level === "positive" ? Kirigami.Theme.positiveTextColor
                                                              : Kirigami.Theme.neutralTextColor)
            font.pointSize: Kirigami.Theme.smallFont.pointSize
        }
    }

    // 搜索词由模型驱动（刷新/清空搜索后回填输入框）；避免输入时重复赋值。
    Connections {
        target: panel.versionModel
        function onChanged() {
            if (!panel.versionModel)
                return
            var modelSearch = panel.versionModel.search || ""
            if (searchField.text !== modelSearch)
                searchField.text = modelSearch
        }
    }

    Component.onCompleted: panel.prepare()
}