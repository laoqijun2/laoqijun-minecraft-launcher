pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami
import ".." as Shared
import "../Format.js" as Format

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
            return c.latestSnapshot !== "" ? qsTrId("download.auto.latestSnapshotWithVersion").arg(c.latestSnapshot) : qsTrId("download.common.latestSnapshot")
        if (c.autoVersion === "latestRelease")
            return c.latestRelease !== "" ? qsTrId("download.auto.latestReleaseWithVersion").arg(c.latestRelease) : qsTrId("download.common.latestRelease")
        if (c.selectedVersionId !== "")
            return qsTrId("download.auto.manualSelection").arg(c.selectedVersionId)
        return qsTrId("download.auto.notLoaded")
    }
    function autoSummaryText() {
        if (!page.ctrl)
            return ""
        var c = page.ctrl
        if (c.previewReady && c.installSummary && c.installSummary.summaryText)
            return c.installSummary.summaryText
        if (c.catalogError !== "" && c.catalogError !== undefined)
            return qsTrId("download.common.catalogReadFailed").arg(c.catalogError)
        if (c.previewError !== "" && c.previewError !== undefined)
            return qsTrId("download.common.previewReadFailed").arg(c.previewError)
        if (c.previewGated === true)
            return qsTrId("download.auto.previewGated")
        if (c.selectedVersionId === "")
            return qsTrId("download.auto.selectVersionHint")
        return qsTrId("download.auto.preparingManifest")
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
        var list = [{ build: "", label: qsTrId("download.common.optiFineNotInstalled") }]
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
            return p.javaComponent ? Format.formatArgs(qsTrId("download.java.requirementWithComponent"), [p.javaMajor, p.javaComponent]) : qsTrId("download.java.requirement").arg(p.javaMajor)
        return qsTrId("download.java.undeclared")
    }
    function optiFineCompatText() {
        if (!page.ctrl || !page.ctrl.optiFineEnabled)
            return ""
        var compat = page.ctrl.optiFineCompatibility || {}
        var label = compat.label || ""
        var reason = compat.reason || ""
        if (label === "" && reason === "")
            return ""
        return reason !== "" ? (label !== "" ? Format.formatArgs(qsTrId("download.page.optiFine.compatWithReason"), [label, reason]) : reason) : label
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
                text: qsTrId("download.page.title")
                color: Kirigami.Theme.textColor
            }
            Item { Layout.fillWidth: true }

            QQC2.TextField {
                id: searchField
                objectName: "searchField"
                Layout.fillWidth: true
                Layout.minimumWidth: Kirigami.Units.gridUnit * 5
                Layout.maximumWidth: Kirigami.Units.gridUnit * 16
                placeholderText: qsTrId("download.page.search.placeholder")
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
                text: page.installing ? qsTrId("download.page.showProgress") : qsTrId("download.page.showResult")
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
                        text: qsTrId("download.auto.title")
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        text: page.ctrl && !page.ctrl.autoVersion && page.ctrl.selectedVersionId
                              ? qsTrId("download.auto.selectedHint") : qsTrId("download.auto.recommendedHint")
                        color: Kirigami.Theme.textColor
                        elide: Text.ElideRight
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing
                    QQC2.Label {
                        text: qsTrId("download.common.version")
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.ComboBox {
                        id: autoVersionCombo
                        objectName: "autoVersionCombo"
                        Layout.preferredWidth: Kirigami.Units.gridUnit * 10
                        model: [qsTrId("download.common.latestRelease"), qsTrId("download.common.latestSnapshot")]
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
                        text: qsTrId("download.auto.loader")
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
                        text: qsTrId("download.common.install")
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
                        text: qsTrId("download.page.manual.title")
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        objectName: "versionCountLabel"
                        text: page.ctrl && page.ctrl.versionModel
                              ? qsTrId("download.page.manual.versionCount").arg(page.ctrl.versionModel.versionCount) : ""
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
                        text: qsTrId("download.common.catalogReadFailed").arg(page.catalogError)
                    }
                    QQC2.Button {
                        objectName: "catalogRetryButton"
                        text: qsTrId("download.common.retry")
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
                            text: qsTrId("download.common.readingCatalog")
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
                            text: page.catalogEmpty ? qsTrId("download.common.catalogEmpty") : qsTrId("download.common.noMatchingVersion")
                            font.bold: true
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            visible: !page.catalogEmpty
                            text: qsTrId("download.page.empty.hint")
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Button {
                            objectName: "emptyClearSearchButton"
                            Layout.alignment: Qt.AlignHCenter
                            visible: !page.catalogEmpty
                            text: qsTrId("download.common.clearSearch")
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
                                        text: Format.formatArgs(qsTrId("download.common.groupCount"), [rowDelegate.label, rowDelegate.count])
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
                                            text: rowDelegate.isLatestRelease ? qsTrId("download.common.latestRelease") : qsTrId("download.common.latestSnapshot")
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
                        text: qsTrId("download.page.noController")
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
                            text: qsTrId("download.page.detail.emptyTitle")
                            color: Kirigami.Theme.textColor
                        }
                        QQC2.Label {
                            objectName: "detailEmptyHint"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            color: Kirigami.Theme.textColor
                            text: qsTrId("download.page.detail.emptyHint")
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
                                    label: qsTrId("download.common.latestRelease")
                                }
                                TagBadge {
                                    objectName: "detailLatestSnapshotBadge"
                                    visible: page.selectedVersion.isLatestSnapshot === true
                                    label: qsTrId("download.common.latestSnapshot")
                                }
                            }
                            QQC2.Label {
                                objectName: "detailMetaLabel"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Kirigami.Theme.textColor
                                text: Format.formatArgs(qsTrId("download.page.detail.meta"), [page.selectedVersion.releaseDate || qsTrId("download.common.unknown"), page.selectedVersion.partition || qsTrId("download.common.unknown")])
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    text: qsTrId("download.common.javaRequirement")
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
                                text: qsTrId("download.page.detail.loading")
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
                                        text: qsTrId("download.page.detail.gatedTitle")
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
                                        text: qsTrId("download.common.retry")
                                        onClicked: if (page.ctrl) page.ctrl.retryPreviewMetadata()
                                    }
                                    QQC2.Button {
                                        objectName: "recoverMetadataButton"
                                        visible: page.ctrl !== null && page.ctrl.previewAllowMetadataSwitch === true
                                        text: qsTrId("download.common.recoverMetadata")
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
                                        text: qsTrId("download.common.previewReadFailed").arg(page.previewError)
                                    }
                                }
                                QQC2.Button {
                                    objectName: "retryPreviewErrorButton"
                                    text: qsTrId("download.common.retry")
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
                            text: qsTrId("download.page.detail.preparing")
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
                                    text: qsTrId("download.common.modLoader")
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
                                    text: qsTrId("download.common.loaderFamily")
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
                                    text: qsTrId("download.common.build")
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
                                    text: qsTrId("download.page.optiFine.title")
                                    color: Kirigami.Theme.textColor
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Label {
                                    objectName: "optiFineSummaryLabel"
                                    text: page.ctrl && page.ctrl.optiFineEnabled ? qsTrId("download.common.optiFineEnabled") : qsTrId("download.common.optiFineDisabled")
                                    color: Kirigami.Theme.textColor
                                    font.pointSize: Kirigami.Theme.defaultFont.pointSize - 1
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: Kirigami.Units.smallSpacing
                                QQC2.Label {
                                    text: qsTrId("download.page.optiFine.release")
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
                                          ? qsTrId("download.common.replaceOptiFinePackage") : qsTrId("download.common.selectOptiFinePackage")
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
                                    text: qsTrId("download.common.officialSite")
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
                                    text: qsTrId("download.page.optiFine.clearPackage")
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
                                    text: qsTrId("download.page.manifest.title")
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
                                text: qsTrId("download.page.manifest.unknownSizes").arg(page.installSummary.unknownItems || 0)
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
                                                text: qsTrId("download.common.itemCount").arg(groupCard.modelData.count || 0)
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
                                    text: qsTrId("download.page.manifest.refresh")
                                    enabled: page.ctrl !== null && page.ctrl.installing !== true
                                    onClicked: if (page.ctrl) page.ctrl.refreshPreview()
                                }
                                Item { Layout.fillWidth: true }
                                QQC2.Button {
                                    objectName: "installButton"
                                    text: qsTrId("download.common.install")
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
                    text: qsTrId("download.page.other.title")
                    color: Kirigami.Theme.textColor
                }
                Item { Layout.fillWidth: true }
                QQC2.Label {
                    text: qsTrId("download.page.other.hint")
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
                        { key: "mods", name: qsTrId("download.page.other.mods"), icon: "plugins", hint: qsTrId("download.page.other.mods.hint"), active: true },
                        { key: "modpacks", name: qsTrId("download.page.other.modpacks"), icon: "package-x-generic", hint: qsTrId("download.page.other.modpacks.hint"), active: true },
                        { key: "resourcepacks", name: qsTrId("download.page.other.resourcepacks"), icon: "folder", hint: qsTrId("download.page.other.comingSoon"), active: false },
                        { key: "shaders", name: qsTrId("download.page.other.shaders"), icon: "video-display", hint: qsTrId("download.page.other.comingSoon"), active: false }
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
        title: qsTrId("download.common.optiFinePackageDialogTitle")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("download.common.fileFilter.optiFine"), qsTrId("download.common.fileFilter.all")]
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