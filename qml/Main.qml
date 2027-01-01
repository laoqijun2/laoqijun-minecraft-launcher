import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

// 单窗口 Kirigami 外壳：左侧常驻导航 + 按需加载页面 + 关闭确认 + 首次运行引导。
// 上下文属性（main.cpp 注入）：app（AppController）、downloads（DownloadController）、
// launcher（OnboardingController）、needsOnboarding；后续批次加入 instances / importer /
// accounts / settings / mods，页面内与这里都用 typeof 守卫，便于独立测试。
Kirigami.ApplicationWindow {
    id: root
    objectName: "appWindow"
    title: "laoqijun-minecraft-launcher"
    width: 1040
    height: 720
    minimumWidth: 760
    minimumHeight: 560

    // 首次运行引导是否显示（初始值来自 shouldShowOnboarding；重开时由 startOnboarding 或
    // settings.onboardingRequested / app 触发）。
    property bool onboardingNeeded: (typeof needsOnboarding !== "undefined" ? needsOnboarding : true)
    // OnboardingController（上下文属性 launcher）与 AppController（上下文属性 app）。
    property var controller: (typeof launcher !== "undefined" ? launcher : null)
    property var appController: (typeof app !== "undefined" ? app : null)

    // 当前导航页：home / download / instances / mods / accounts / settings。
    property string currentNav: "home"
    // 仅用于测试与排障：设为非空时强制用该 QML 路径加载（例如 "pages/__missing__.qml"），
    // 用来验证「页面加载失败或尚未就绪」占位态；正常运行保持空字符串。
    property string pageSourceOverride: ""
    // 页面加载失败后点「重试」时短暂清空页面源再恢复，触发 Loader 重新加载同一页面。
    property bool pageLoadPending: false
    // 实例管理/新建窗口：由主窗口按需用 Qt.createComponent 创建；窗口自行 close()，这里经 closing 清理引用与组件。
    property var newInstanceComponent: null
    property var newInstanceWindow: null
    property string pendingNewInstanceTab: "custom"
    property var instanceWindowComponent: null
    property var instanceWindows: ({})
    property var pendingInstanceIds: []
    // 子窗口创建失败提示按“文案工厂 + 原始动态文本”保存，展示为只读绑定，语言切换后自动重译。
    property var windowErrorSpec: null
    property string windowErrorRaw: ""
    readonly property string windowError: root.windowErrorRaw.length > 0 ? root.windowErrorRaw : (root.windowErrorSpec ? root.windowErrorSpec() : "")

    readonly property var navItems: [
        { key: "home", label: qsTrId("home.nav.home"), icon: "go-home" },
        { key: "download", label: qsTrId("home.nav.download"), icon: "download" },
        { key: "instances", label: qsTrId("home.nav.instances"), icon: "view-list-details" },
        { key: "mods", label: qsTrId("home.nav.mods"), icon: "plugins" },
        { key: "accounts", label: qsTrId("home.nav.accounts"), icon: "user-identity" },
        { key: "settings", label: qsTrId("home.nav.settings"), icon: "configure" }
    ]
    readonly property var pageSources: ({
        "home": "pages/HomePage.qml",
        "download": "pages/DownloadPage.qml",
        "instances": "pages/InstancesPage.qml",
        "mods": "pages/ModsPage.qml",
        "accounts": "pages/AccountsPage.qml",
        "settings": "pages/SettingsPage.qml"
    })
    // 页面按需加载：Loader 只加载当前导航项对应的页面；切换导航时旧页面被卸载销毁，
    // 未访问的页面不会创建（页面状态由控制器保存，不在 QML 里留副本）。
    readonly property string currentPageSource: {
        if (root.pageSourceOverride.length > 0)
            return root.pageSourceOverride
        return root.pageSources[root.currentNav] || ""
    }
    readonly property bool pageFailed: pageLoader.status === Loader.Error || pageLoader.status === Loader.Null

    // 页面间跳转：只接受已登记的导航键，忽略未知/空值。
    function navigate(page) {
        const target = String(page || "").trim()
        if (target === "" || !root.pageSources[target])
            return
        root.currentNav = target
    }
    // 重新运行首次运行引导：重载 OnboardingController 状态，并切到全窗口向导（隐藏导航）。
    function startOnboarding() {
        if (root.controller && typeof root.controller.reload === "function")
            root.controller.reload()
        root.onboardingNeeded = true
    }
    function finishOnboarding() {
        root.onboardingNeeded = false
        root.currentNav = "home"
    }
    // 重试加载当前页面：清空页面源让 Loader 卸载，下一轮事件循环再恢复绑定并重新加载。
    function retryPage() {
        if (root.pageLoadPending)
            return
        root.pageLoadPending = true
        Qt.callLater(function() { root.pageLoadPending = false })
    }

    function setWindowError(spec, raw) {
        root.windowErrorSpec = spec || null
        root.windowErrorRaw = raw || ""
    }

    // ---- 添加实例窗口（单个；已打开时切页签并置前，关闭后销毁窗口与组件） ----
    function openNewInstanceWindow(tab) {
        var initial = String(tab || "").trim() === "pack" ? "pack" : "custom"
        root.setWindowError(null, "")
        if (root.newInstanceWindow) {
            if (!root.newInstanceWindow.visible && typeof root.newInstanceWindow.open === "function") {
                root.newInstanceWindow.open(initial)
                return
            }
            if (typeof root.newInstanceWindow.setTab === "function")
                root.newInstanceWindow.setTab(initial)
            if (!root.newInstanceWindow.visible)
                root.newInstanceWindow.show()
            root.newInstanceWindow.raise()
            return
        }
        root.pendingNewInstanceTab = initial
        if (root.newInstanceComponent)
            return
        var comp = Qt.createComponent("dialogs/NewInstanceWindow.qml")
        root.newInstanceComponent = comp
        if (comp.status === Component.Ready) {
            root.createNewInstanceWindow()
        } else if (comp.status === Component.Error) {
            root.failNewInstanceWindow()
        } else {
            comp.statusChanged.connect(function() {
                if (root.newInstanceComponent !== comp)
                    return
                if (comp.status === Component.Ready)
                    root.createNewInstanceWindow()
                else if (comp.status === Component.Error)
                    root.failNewInstanceWindow()
            })
        }
    }
    function failNewInstanceWindow() {
        var comp = root.newInstanceComponent
        root.newInstanceComponent = null
        if (comp && typeof comp.destroy === "function")
            comp.destroy()
        root.setWindowError(function() { return qsTrId("home.shell.windowError.newInstance") })
    }
    function createNewInstanceWindow() {
        var comp = root.newInstanceComponent
        if (!comp || comp.status !== Component.Ready || root.newInstanceWindow)
            return
        var win = comp.createObject(null, { "initialTab": root.pendingNewInstanceTab })
        if (!win) {
            root.failNewInstanceWindow()
            return
        }
        root.newInstanceWindow = win
        win.closing.connect(function(close) { root.onNewInstanceWindowClosing(win) })
        if (typeof win.open === "function")
            win.open(root.pendingNewInstanceTab)
        else
            win.show()
    }
    function onNewInstanceWindowClosing(win) {
        if (root.newInstanceWindow !== win)
            return
        root.newInstanceWindow = null
        var comp = root.newInstanceComponent
        root.newInstanceComponent = null
        Qt.callLater(function() {
            if (win && typeof win.destroy === "function")
                win.destroy()
            if (comp && typeof comp.destroy === "function")
                comp.destroy()
        })
    }

    // ---- 实例管理窗口（每个实例 id 只开一个；按 id 固定，不依赖主窗口当前选中项） ----
    function openInstanceWindow(instanceId) {
        var id = String(instanceId || "").trim()
        if (id.length === 0)
            return
        root.setWindowError(null, "")
        var existing = root.instanceWindows[id]
        if (existing) {
            if (typeof existing.open === "function")
                existing.open()
            else {
                if (!existing.visible)
                    existing.show()
                existing.raise()
            }
            return
        }
        for (var i = 0; i < root.pendingInstanceIds.length; ++i) {
            if (root.pendingInstanceIds[i] === id)
                return
        }
        root.pendingInstanceIds = root.pendingInstanceIds.concat([id])
        if (root.instanceWindowComponent) {
            if (root.instanceWindowComponent.status === Component.Ready)
                root.createPendingInstanceWindows()
            return
        }
        var comp = Qt.createComponent("dialogs/InstanceWindow.qml")
        root.instanceWindowComponent = comp
        if (comp.status === Component.Ready) {
            root.createPendingInstanceWindows()
        } else if (comp.status === Component.Error) {
            root.failInstanceWindowComponent()
        } else {
            comp.statusChanged.connect(function() {
                if (root.instanceWindowComponent !== comp)
                    return
                if (comp.status === Component.Ready)
                    root.createPendingInstanceWindows()
                else if (comp.status === Component.Error)
                    root.failInstanceWindowComponent()
            })
        }
    }
    function failInstanceWindowComponent() {
        var comp = root.instanceWindowComponent
        root.instanceWindowComponent = null
        root.pendingInstanceIds = []
        if (comp && typeof comp.destroy === "function")
            comp.destroy()
        root.setWindowError(function() { return qsTrId("home.shell.windowError.instanceWindow") })
    }
    function createPendingInstanceWindows() {
        var comp = root.instanceWindowComponent
        if (!comp || comp.status !== Component.Ready)
            return
        var pending = root.pendingInstanceIds
        root.pendingInstanceIds = []
        for (var i = 0; i < pending.length; ++i)
            root.createInstanceWindow(pending[i], comp)
    }
    function createInstanceWindow(id, comp) {
        if (root.instanceWindows[id])
            return
        var win = comp.createObject(null, { "instanceId": id })
        if (!win) {
            root.setWindowError(function() { return qsTrId("home.shell.windowError.instanceWindow") })
            return
        }
        root.instanceWindows[id] = win
        win.closing.connect(function(close) { root.onInstanceWindowClosing(id, win) })
        if (typeof win.open === "function")
            win.open()
        else {
            win.show()
            win.raise()
        }
    }
    function onInstanceWindowClosing(id, win) {
        if (root.instanceWindows[id] === win)
            root.instanceWindows[id] = null
        var remaining = 0
        for (var key in root.instanceWindows) {
            if (root.instanceWindows[key])
                remaining++
        }
        Qt.callLater(function() {
            if (win && typeof win.destroy === "function")
                win.destroy()
            if (remaining === 0 && root.pendingInstanceIds.length === 0 && root.instanceWindowComponent) {
                var comp = root.instanceWindowComponent
                root.instanceWindowComponent = null
                if (comp && typeof comp.destroy === "function")
                    comp.destroy()
            }
        })
    }
    // 主窗口真正关闭（退出确认已通过或没有退出协调器）时，一并关闭受管子窗口，避免留下窗口让进程不退。
    function closeManagedWindows() {
        if (root.newInstanceWindow)
            root.newInstanceWindow.close()
        for (var id in root.instanceWindows) {
            if (root.instanceWindows[id])
                root.instanceWindows[id].close()
        }
    }

    // 关闭按钮/窗口关闭统一交给 AppController：先弹确认，不直接退出；确认后由控制器取消任务、
    // detach 游戏并退出。退出流程已开始时接受关闭，避免退出过程中再次拦截。
    onClosing: function(close) {
        if (directoryLoader.controller && directoryLoader.controller.busy) {
            close.accepted = false
            return
        }
        if (!root.appController || root.appController.quitting) {
            root.closeManagedWindows()
            close.accepted = true
            return
        }
        close.accepted = false
        root.appController.requestClose()
    }

    // 页面通过 app.navigate("download") 跳转；AppController 只发请求，由这里切换导航。
    Connections {
        target: root.appController
        function onNavigationRequested(page) {
            root.navigate(page)
        }
    }

    // 设置页「重新运行首次运行引导」（settings 上下文属性在 06 集成时由 main.cpp 提供）。
    Connections {
        target: (typeof settings !== "undefined" ? settings : null)
        function onOnboardingRequested() {
            root.startOnboarding()
        }
    }

    // 引导完成/微软账号保存：与旧外壳一致——完成回到主界面首页；已保存账号时若不在引导中则回首页。
    Connections {
        target: root.controller
        function onMicrosoftAccountSaved() {
            if (!root.onboardingNeeded)
                root.currentNav = "home"
        }
        function onFinished() {
            root.finishOnboarding()
        }
    }

    // 首次运行引导：作为全窗口内容替换导航壳（隐藏导航）；完成后销毁向导（低占用）。
    Loader {
        id: onboardingLoader
        objectName: "onboardingLoader"
        anchors.fill: parent
        z: 2
        active: root.onboardingNeeded
        visible: root.onboardingNeeded
        sourceComponent: onboardingComponent
    }
    Component {
        id: onboardingComponent
        OnboardingWizard {
            objectName: "onboardingPage"
            controller: root.controller
        }
    }

    // 主界面：左侧常驻导航 + 右侧按需加载的内容区。
    RowLayout {
        id: shell
        anchors.fill: parent
        spacing: 0
        visible: !root.onboardingNeeded

        // ---- 左侧窄导航（约 196px）----
        Rectangle {
            id: sidebar
            objectName: "sidebar"
            Layout.fillHeight: true
            Layout.preferredWidth: Kirigami.Units.gridUnit * 11
            Layout.minimumWidth: Kirigami.Units.gridUnit * 10
            color: Kirigami.Theme.backgroundColor

            ColumnLayout {
                anchors.fill: parent
                anchors.topMargin: Kirigami.Units.largeSpacing
                anchors.leftMargin: Kirigami.Units.smallSpacing
                anchors.rightMargin: Kirigami.Units.smallSpacing
                anchors.bottomMargin: Kirigami.Units.smallSpacing
                spacing: Kirigami.Units.smallSpacing

                // 应用图标 + 名称
                RowLayout {
                    Layout.fillWidth: true
                    Layout.leftMargin: Kirigami.Units.smallSpacing
                    Layout.rightMargin: Kirigami.Units.smallSpacing
                    Layout.bottomMargin: Kirigami.Units.smallSpacing
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Icon {
                        source: "applications-games"
                        implicitWidth: Kirigami.Units.iconSizes.medium
                        implicitHeight: Kirigami.Units.iconSizes.medium
                        color: Kirigami.Theme.highlightColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        text: qsTrId("home.shell.appName")
                        elide: Text.ElideRight
                        font.bold: true
                        color: Kirigami.Theme.textColor
                    }
                }

                Repeater {
                    model: root.navItems
                    delegate: Rectangle {
                        id: navItem
                        objectName: "nav-" + modelData.key
                        Layout.fillWidth: true
                        Layout.preferredHeight: Kirigami.Units.gridUnit * 2.3
                        radius: Kirigami.Units.cornerRadius
                        readonly property bool selected: root.currentNav === modelData.key
                        color: selected
                               ? Kirigami.Theme.highlightColor
                               : (navHover.hovered ? Kirigami.Theme.alternateBackgroundColor
                                                   : "transparent")
                        border.width: navItem.activeFocus ? 1 : 0
                        border.color: selected ? Kirigami.Theme.highlightedTextColor
                                              : Kirigami.Theme.highlightColor
                        activeFocusOnTab: true
                        Accessible.role: Accessible.PageTab
                        Accessible.name: modelData.label
                        Accessible.selected: navItem.selected
                        Accessible.onPressAction: root.navigate(modelData.key)
                        Keys.onReturnPressed: root.navigate(modelData.key)
                        Keys.onEnterPressed: root.navigate(modelData.key)
                        Keys.onSpacePressed: root.navigate(modelData.key)

                        HoverHandler { id: navHover }
                        TapHandler {
                            onTapped: root.navigate(modelData.key)
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: Kirigami.Units.smallSpacing * 1.5
                            anchors.rightMargin: Kirigami.Units.smallSpacing
                            spacing: Kirigami.Units.smallSpacing
                            Kirigami.Icon {
                                source: modelData.icon
                                implicitWidth: Kirigami.Units.iconSizes.small
                                implicitHeight: Kirigami.Units.iconSizes.small
                                color: navItem.selected ? Kirigami.Theme.highlightedTextColor
                                                        : Kirigami.Theme.textColor
                            }
                            QQC2.Label {
                                Layout.fillWidth: true
                                text: modelData.label
                                elide: Text.ElideRight
                                font.bold: navItem.selected
                                color: navItem.selected ? Kirigami.Theme.highlightedTextColor
                                                        : Kirigami.Theme.textColor
                            }
                        }
                    }
                }

                Item { Layout.fillHeight: true }
            }

            // 导航与内容区之间的细分隔线（主题语义色）。
            Rectangle {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: 1
                color: Kirigami.Theme.alternateBackgroundColor
            }
        }

        // ---- 右侧内容区：按需加载当前页面 ----
        Item {
            id: contentHost
            objectName: "contentHost"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            Loader {
                id: pageLoader
                objectName: "pageLoader"
                anchors.fill: parent
                // 只在游戏启动后的隐藏策略生效时释放可恢复的首页、下载页；
                // 普通最小化和正在编辑设置的页面不受影响，控制器及任务保持常驻。
                readonly property bool suspended: !!root.appController && !!root.appController.hiddenByPolicy
                    && (root.currentNav === "home" || root.currentNav === "download")
                active: !root.onboardingNeeded && !suspended
                source: root.onboardingNeeded || root.pageLoadPending ? "" : root.currentPageSource
            }

            // 加载中：小尺寸 BusyIndicator + 文案（避免骨架屏闪烁）。
            ColumnLayout {
                anchors.centerIn: parent
                spacing: Kirigami.Units.smallSpacing
                visible: pageLoader.status === Loader.Loading
                QQC2.BusyIndicator {
                    Layout.alignment: Qt.AlignHCenter
                    running: pageLoader.status === Loader.Loading
                    implicitWidth: Kirigami.Units.iconSizes.medium
                    implicitHeight: Kirigami.Units.iconSizes.medium
                }
                QQC2.Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTrId("home.shell.loadingPage")
                    color: Kirigami.Theme.neutralTextColor
                }
            }

            // 页面文件加载失败或尚未就绪：说明情况并提供「重试」/「返回首页」，不空白、不崩溃。
            // 首页占位保留「重新运行首次运行引导」入口。
            Item {
                id: pagePlaceholder
                objectName: "pagePlaceholder"
                anchors.fill: parent
                visible: root.pageFailed
                property string pageKey: root.currentNav

                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - Kirigami.Units.gridUnit * 6,
                                    Kirigami.Units.gridUnit * 30)
                    spacing: Kirigami.Units.largeSpacing

                    Kirigami.Icon {
                        Layout.alignment: Qt.AlignHCenter
                        source: "applications-system"
                        implicitWidth: Kirigami.Units.iconSizes.huge
                        implicitHeight: Kirigami.Units.iconSizes.huge
                        color: Kirigami.Theme.disabledTextColor
                    }
                    Kirigami.Heading {
                        objectName: "placeholderTitle"
                        Layout.alignment: Qt.AlignHCenter
                        level: 2
                        text: qsTrId("home.shell.placeholder.title")
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        objectName: "placeholderText"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.currentNav === "home"
                              ? qsTrId("home.shell.placeholder.home")
                              : qsTrId("home.shell.placeholder.other")
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "retryButton"
                            highlighted: true
                            text: qsTrId("home.common.retry")
                            onClicked: root.retryPage()
                        }
                        QQC2.Button {
                            objectName: "reopenOnboardingButton"
                            visible: root.currentNav === "home"
                            text: qsTrId("home.shell.reopenOnboarding")
                            onClicked: root.startOnboarding()
                        }
                        QQC2.Button {
                            objectName: "placeholderBackButton"
                            visible: root.currentNav !== "home"
                            text: qsTrId("home.shell.backHome")
                            onClicked: root.navigate("home")
                        }
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        visible: root.currentPageSource.length > 0
                        text: root.currentPageSource
                        font.pointSize: Kirigami.Theme.smallFont.pointSize
                        color: Kirigami.Theme.disabledTextColor
                        elide: Text.ElideMiddle
                    }
                }
            }
        }
    }

    // 子窗口创建失败时的明确提示（不静默失败）。
    Rectangle {
        objectName: "windowErrorBanner"
        visible: root.windowError.length > 0
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: windowErrorLabel.implicitHeight + Kirigami.Units.smallSpacing * 2
        color: Kirigami.Theme.negativeBackgroundColor
        border.width: 1
        border.color: Kirigami.Theme.negativeTextColor
        z: 5
        QQC2.Label {
            id: windowErrorLabel
            objectName: "windowErrorLabel"
            anchors.fill: parent
            anchors.margins: Kirigami.Units.smallSpacing
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.negativeTextColor
            text: root.windowError
        }
    }

    // 未使用时不创建弹窗。首次归并提示和手动打开经同一个请求入口。
    Loader {
        id: directoryLoader
        readonly property var controller: typeof gameDirectory !== "undefined" ? gameDirectory : null
        readonly property bool offerMigration: !!controller && controller.needsMigration
            && root.visible && !root.onboardingNeeded
        property bool prompted: false
        active: false
        source: "GameDirectoryDialog.qml"
        readonly property QQC2.Dialog popup: item as QQC2.Dialog
        function promptOnce() {
            if (offerMigration && !prompted && !controller.busy) {
                prompted = true
                controller.requestChange()
            }
        }
        Component.onCompleted: Qt.callLater(promptOnce)
        onOfferMigrationChanged: if (offerMigration) Qt.callLater(promptOnce)
        function releaseClosed() {
            if (popup && !popup.visible && !controller.busy) active = false
        }
        Connections {
            target: directoryLoader.controller
            function onChangeRequested() {
                directoryLoader.prompted = true
                directoryLoader.active = true
                if (directoryLoader.popup) directoryLoader.popup.open()
            }
        }
        Connections {
            target: directoryLoader.item
            function onClosed() { Qt.callLater(directoryLoader.releaseClosed) }
        }
    }

    // 确认是否显示由控制器决定，取消后释放整个弹窗。
    Loader {
        active: !!root.appController && !!root.appController.quitDialogVisible
        sourceComponent: QuitConfirmDialog { controller: root.appController }
    }
}