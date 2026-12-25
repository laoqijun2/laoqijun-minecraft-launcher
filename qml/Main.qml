pragma ComponentBehavior: Bound
import QtQuick
import org.kde.kirigami as Kirigami

Kirigami.ApplicationWindow {
    id: root
    title: "laoqijun-minecraft-launcher"
    width: 960
    height: 700
    minimumWidth: 720
    minimumHeight: 540

    // 集成时由 C++ 通过上下文属性 "needsOnboarding" 设置：shouldShowOnboarding(loadOnboardingSettings())
    property bool onboardingNeeded: (typeof needsOnboarding !== "undefined" ? needsOnboarding : true)
    // 集成时设为 OnboardingController 与 HomeController 实例（上下文属性 "launcher" / "home"）。
    property var controller: (typeof launcher !== "undefined" ? launcher : null)
    property var homeController: (typeof home !== "undefined" ? home : null)

    signal launchHomeRequested()
    onLaunchHomeRequested: {
        if (root.homeController)
            root.homeController.enterHome()
    }

    function showHome() {
        if (pageStack.currentItem && pageStack.currentItem.objectName === "homePage")
            return
        pageStack.replace(root.homePage.createObject(root))
        root.launchHomeRequested()
    }

    function showOnboarding() {
        if (pageStack.currentItem && pageStack.currentItem.objectName === "onboardingPage")
            return
        pageStack.replace(root.wizardPage.createObject(root))
    }

    onOnboardingNeededChanged: {
        if (root.onboardingNeeded)
            root.showOnboarding()
        else
            root.showHome()
    }

    pageStack.initialPage: root.onboardingNeeded ? root.wizardPage.createObject(root)
                                                 : root.homePage.createObject(root)

    Component.onCompleted: {
        if (!root.onboardingNeeded)
            root.launchHomeRequested()
    }

    Connections {
        target: root.controller
        function onMicrosoftAccountSaved() {
            if (!root.onboardingNeeded && root.homeController)
                root.homeController.enterHome()
        }
        function onFinished() {
            if (root.onboardingNeeded)
                root.onboardingNeeded = false
            else
                root.showHome()
        }
    }

    Connections {
        target: root.homeController
        function onOnboardingRequested() {
            root.onboardingNeeded = true
        }
    }

    property Component wizardPage: Component {
        OnboardingWizard {
            objectName: "onboardingPage"
            controller: root.controller
        }
    }

    property Component homePage: Component {
        HomePage {
            objectName: "homePage"
            controller: root.homeController
        }
    }
}
