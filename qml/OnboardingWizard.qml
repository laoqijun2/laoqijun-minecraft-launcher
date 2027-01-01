import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami
import "Format.js" as Format

// 首次运行向导（全 QML）：步骤页面位于 qml/onboarding/（与主界面下载页 pages/DownloadPage.qml 分开）。
// 由 Main.qml 在 onboardingNeeded 时全窗口呈现；controller 绑定上下文属性 launcher。
Kirigami.ScrollablePage {
    id: root

    property var controller: (typeof launcher !== "undefined" ? launcher : null)
    property bool configureJava: false
    property int stepIndex: 0

    readonly property bool includeJava: root.configureJava
        || (root.controller ? root.controller.needJavaPage : true)
    readonly property bool includeAppearance: root.controller ? root.controller.needAppearancePage : true
    readonly property bool includeDownload: root.controller ? root.controller.needDownloadPage : true

    readonly property var steps: {
        var list = [];
        if (root.includeJava)
            list.push({ title: qsTrId("home.onboarding.step.java"), page: "onboarding/JavaPage.qml" });
        if (root.includeAppearance)
        list.push({ title: qsTrId("home.onboarding.step.appearance"), page: "onboarding/AppearancePage.qml" });
        if (root.includeDownload)
        list.push({ title: qsTrId("home.onboarding.step.download"), page: "onboarding/DownloadPage.qml" });
        list.push({ title: qsTrId("home.onboarding.step.login"), page: "onboarding/LoginPage.qml" });
        list.push({ title: qsTrId("home.onboarding.step.finish"), page: "onboarding/FinishPage.qml" });
        return list;
    }
    readonly property int stepCount: steps.length
    readonly property int clampedIndex: Math.min(Math.max(stepIndex, 0), stepCount - 1)
    readonly property var currentStep: steps[root.clampedIndex]

    title: qsTrId("home.onboarding.title").arg(currentStep ? currentStep.title : "")

    onCurrentStepChanged: {
        if (root.currentStep && !stepLoader.source.toString().endsWith(root.currentStep.page))
            stepLoader.setSource(root.currentStep.page, { "controller": root.controller })
    }

    Component.onCompleted: {
        if (root.controller)
            root.controller.detectJava()
    }

    function nextStep() {
        root.stepIndex = Math.min(root.clampedIndex + 1, root.stepCount - 1)
    }

    function reconfigureJava() {
        if (root.controller)
            root.controller.showJavaPage()
        root.configureJava = true
        root.stepIndex = 0
    }

    function signInMicrosoft() {
        if (root.controller)
            root.controller.signInMicrosoft()
    }

    function signInWithDeviceCode() {
        if (root.controller)
            root.controller.signInWithDeviceCode()
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: Kirigami.Units.largeSpacing

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Repeater {
                model: root.stepCount
                delegate: Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Kirigami.Units.smallSpacing * 2
                    radius: Kirigami.Units.smallSpacing
                    color: index <= root.stepIndex ? Kirigami.Theme.highlightColor
                                                   : Kirigami.Theme.alternateBackgroundColor
                }
            }
        }

        QQC2.Label {
            Layout.fillWidth: true
            text: Format.formatArgs(qsTrId("home.onboarding.stepStatus"), [root.stepIndex + 1, root.stepCount, currentStep ? currentStep.title : ""])
            color: Kirigami.Theme.textColor
        }

        Loader {
            id: stepLoader
            Layout.fillWidth: true
            onLoaded: {
                if (item["skipRequested"])
                    item["skipRequested"].connect(root.nextStep)
                if (item["signInRequested"])
                    item["signInRequested"].connect(root.signInMicrosoft)
                if (item["deviceCodeSignInRequested"])
                    item["deviceCodeSignInRequested"].connect(root.signInWithDeviceCode)
                if (item["configureJavaRequested"])
                    item["configureJavaRequested"].connect(root.reconfigureJava)
            }
        }

        QQC2.Label {
            objectName: "wizardStatusLabel"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: root.controller ? Kirigami.Theme.textColor : Kirigami.Theme.neutralTextColor
            text: root.controller ? root.controller.statusText
                                  : qsTrId("home.onboarding.disconnected")
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: Kirigami.Units.smallSpacing
            spacing: Kirigami.Units.smallSpacing

            Item { Layout.fillWidth: true }

            QQC2.Button {
                text: qsTrId("home.onboarding.previous")
                enabled: root.clampedIndex > 0 || root.configureJava
                onClicked: {
                    if (root.clampedIndex > 0) {
                        root.stepIndex--
                    } else if (root.configureJava) {
                        root.configureJava = false
                        root.stepIndex = root.stepCount - 1
                    }
                }
            }
            QQC2.Button {
                text: root.clampedIndex === root.stepCount - 1 ? qsTrId("home.onboarding.finish") : qsTrId("home.onboarding.next")
                enabled: root.controller !== null
                onClicked: {
                    if (root.clampedIndex === root.stepCount - 1) {
                        root.controller.finish()
                    } else {
                        root.nextStep()
                    }
                }
            }
        }
    }
}