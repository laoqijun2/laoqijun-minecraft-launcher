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

    readonly property var navItems: [
        { key: "home", label: "首页", icon: "go-home" },
        { key: "download", label: "下载", icon: "download" },
        { key: "instances", label: "实例", icon: "view-list-details" },
        { key: "mods", label: "模组", icon: "plugins" },
        { key: "accounts", label: "账号", icon: "user-identity" },
        { key: "settings", label: "设置", icon: "configure" }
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

    // 关闭按钮/窗口关闭统一交给 AppController：先弹确认，不直接退出；确认后由控制器取消任务、
    // detach 游戏并退出。退出流程已开始时接受关闭，避免退出过程中再次拦截。
    onClosing: function(close) {
        if (!root.appController || root.appController.quitting) {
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
                        text: "Minecraft 启动器"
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
                // 引导显示期间不加载主界面页面（低占用）；离开引导后再按当前导航加载。
                active: !root.onboardingNeeded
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
                    text: "正在加载页面…"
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
                        text: "页面加载失败或尚未就绪"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        objectName: "placeholderText"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.currentNav === "home"
                              ? "QML 首页加载失败或尚未就绪。可以重试加载；也可以重新运行首次运行引导。"
                              : "这个页面加载失败或尚未就绪。可以重试加载，或返回首页。"
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: Kirigami.Units.smallSpacing
                        QQC2.Button {
                            objectName: "retryButton"
                            highlighted: true
                            text: "重试"
                            onClicked: root.retryPage()
                        }
                        QQC2.Button {
                            objectName: "reopenOnboardingButton"
                            visible: root.currentNav === "home"
                            text: "重新运行首次运行引导"
                            onClicked: root.startOnboarding()
                        }
                        QQC2.Button {
                            objectName: "placeholderBackButton"
                            visible: root.currentNav !== "home"
                            text: "返回首页"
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

    // 关闭确认对话框：说明文案与按钮动作都来自 AppController；组件独立可复用。
    QuitConfirmDialog {
        id: quitConfirmDialog
        controller: root.appController
    }
}
