import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

Kirigami.ScrollablePage {
    id: root

    property var controller: (typeof launcher !== "undefined" ? launcher : null)
    property bool javaDetected: false
    property bool configureJava: false
    property int stepIndex: 0

    readonly property var steps: {
        var list = [];
        if (!root.javaDetected || root.configureJava)
            list.push({ title: "Java 运行时", page: "pages/JavaPage.qml" });
        list.push({ title: "外观", page: "pages/AppearancePage.qml" });
        list.push({ title: "下载源与代理", page: "pages/DownloadPage.qml" });
        list.push({ title: "微软账号", page: "pages/LoginPage.qml" });
        list.push({ title: "完成", page: "pages/FinishPage.qml" });
        return list;
    }
    readonly property int stepCount: steps.length
    readonly property var currentStep: steps[Math.min(Math.max(stepIndex, 0), stepCount - 1)]

    title: "首次运行引导 · " + (currentStep ? currentStep.title : "")

    onCurrentStepChanged: {
        if (root.currentStep)
            stepLoader.setSource(root.currentStep.page, { "controller": root.controller })
    }

    onJavaDetectedChanged: {
        var currentUrl = stepLoader.source.toString()
        var newIndex = -1
        for (var i = 0; i < steps.length; ++i) {
            if (currentUrl.endsWith(steps[i].page)) {
                newIndex = i
                break
            }
        }
        stepIndex = newIndex >= 0 ? newIndex : 0
    }

    Component.onCompleted: {
        if (root.controller)
            root.controller.detectJava()
    }

    Connections {
        target: root.controller
        function onChanged() {
            if (!root.controller)
                return
            var status = root.controller.statusText
            var failed = status.indexOf("无法识别") >= 0
                         || status.indexOf("未检测到") >= 0
                         || status.indexOf("尚未指定") >= 0
                         || status.indexOf("失败") >= 0
            root.javaDetected = Boolean(root.controller.javaPath) && !failed
        }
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
            text: "步骤 " + (root.stepIndex + 1) + " / " + root.stepCount
                  + " · " + (currentStep ? currentStep.title : "")
            color: Kirigami.Theme.textColor
        }

        Loader {
            id: stepLoader
            Layout.fillWidth: true
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: root.controller ? Kirigami.Theme.textColor : Kirigami.Theme.neutralTextColor
            text: root.controller ? root.controller.statusText
                                  : "未连接引导控制器（launcher 上下文属性）"
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: Kirigami.Units.smallSpacing
            spacing: Kirigami.Units.smallSpacing

            Item { Layout.fillWidth: true }

            QQC2.Button {
                text: "上一步"
                enabled: root.stepIndex > 0 || root.configureJava
                onClicked: {
                    if (root.stepIndex > 0) {
                        root.stepIndex--
                    } else if (root.configureJava) {
                        root.configureJava = false
                        root.stepIndex = root.stepCount - 1
                    }
                }
            }
            QQC2.Button {
                text: root.stepIndex === root.stepCount - 1 ? "完成" : "下一步"
                enabled: root.controller !== null
                onClicked: {
                    if (root.stepIndex === root.stepCount - 1) {
                        root.controller.finish()
                    } else {
                        root.stepIndex = Math.min(root.stepIndex + 1, root.stepCount - 1)
                    }
                }
            }
        }
    }

    Connections {
        target: stepLoader.item
        function onSkipRequested() {
            root.stepIndex = Math.min(root.stepIndex + 1, root.stepCount - 1)
        }
        function onSignInRequested() {
            if (root.controller)
                root.controller.signInMicrosoft()
        }
        function onConfigureJavaRequested() {
            root.configureJava = true
            root.stepIndex = 0
        }
    }
}
