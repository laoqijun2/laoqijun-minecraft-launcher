import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

Kirigami.ApplicationWindow {
    id: root
    title: "Local Launcher"
    width: 960
    height: 700
    minimumWidth: 720
    minimumHeight: 540

    // 集成时由 C++ 设置：shouldShowOnboarding(loadOnboardingSettings())
    property bool onboardingNeeded: true
    // 集成时设为 OnboardingController 实例（也可直接作为上下文属性 "launcher" 提供）。
    property var controller: (typeof launcher !== "undefined" ? launcher : null)

    signal launchHomeRequested()

    function showHome() {
        pageStack.replace(root.homePage.createObject(root))
    }

    onOnboardingNeededChanged: {
        if (onboardingNeeded)
            pageStack.push(root.wizardPage.createObject(root))
        else
            root.showHome()
    }

    pageStack.initialPage: OnboardingWizard {
        controller: root.controller
    }

    Connections {
        target: root.controller
        function onFinished() {
            if (root.onboardingNeeded)
                root.onboardingNeeded = false
            else
                root.showHome()
            root.launchHomeRequested()
        }
    }

    property Component wizardPage: Component {
        OnboardingWizard {
            controller: root.controller
        }
    }

    property Component homePage: Component {
        Kirigami.ScrollablePage {
            title: "Local Launcher"

            ColumnLayout {
                anchors.left: parent.left
                anchors.right: parent.right
                spacing: Kirigami.Units.largeSpacing

                Kirigami.Heading {
                    Layout.fillWidth: true
                    level: 1
                    text: "主界面"
                }
                QQC2.Label {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: "首次运行引导已完成。集成时把这里替换为现有主页面；"
                          + "launchHomeRequested() 可用于触发首页的 1200 ms 延迟清单刷新。"
                }
            }

            Component.onCompleted: root.launchHomeRequested()
        }
    }
}
