import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: qsTrId("home.onboarding.step.java")
    spacing: Kirigami.Units.largeSpacing
            
    function syncFromController() {
        if (!root.controller)
            return
        javaField.text = root.controller.javaPath
        detectCheck.checked = root.controller.autoDetectJava
        downloadCheck.checked = root.controller.autoDownloadJava
        minSpin.value = root.controller.minMemoryMb
        maxSpin.value = root.controller.maxMemoryMb
    }

    Connections {
        target: root.controller
        function onChanged() { root.syncFromController() }
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: qsTrId("home.onboarding.step.java")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.java.intro")
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.smallSpacing

        QQC2.TextField {
            id: javaField
            Layout.fillWidth: true
            placeholderText: qsTrId("home.onboarding.java.pathPlaceholder")
            text: root.controller ? root.controller.javaPath : ""
            onTextEdited: {
                if (root.controller)
                    root.controller.javaPath = text
            }
        }
        QQC2.Button {
            text: qsTrId("home.common.browse")
            onClicked: javaFileDialog.open()
        }
        QQC2.Button {
            text: qsTrId("home.onboarding.java.detect")
            onClicked: {
                if (root.controller)
                    root.controller.detectJava()
            }
        }
    }

    FileDialog {
        id: javaFileDialog
        title: qsTrId("home.onboarding.java.file.title")
        fileMode: FileDialog.OpenFile
        acceptLabel: qsTrId("files.common.open")
        rejectLabel: qsTrId("files.common.cancel")
        nameFilters: [qsTrId("home.onboarding.java.file.filter.java"), qsTrId("home.onboarding.java.file.filter.all")]
        onAccepted: {
            var path = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
            if (root.controller)
                root.controller.chooseJavaPath(path)
        }
    }

    QQC2.CheckBox {
        id: detectCheck
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.java.autoDetect")
        checked: root.controller ? root.controller.autoDetectJava : true
        onToggled: {
            if (root.controller)
                root.controller.autoDetectJava = checked
        }
    }

    QQC2.CheckBox {
        id: downloadCheck
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.java.autoDownload")
        checked: root.controller ? root.controller.autoDownloadJava : true
        onToggled: {
            if (root.controller)
                root.controller.autoDownloadJava = checked
        }
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 3
        text: qsTrId("home.onboarding.java.memory.title")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.java.memory.intro")
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.largeSpacing

        QQC2.Label { text: qsTrId("home.onboarding.java.memory.min") }
        QQC2.SpinBox {
            id: minSpin
            from: 128
            to: 65536
            stepSize: 256
            value: root.controller ? root.controller.minMemoryMb : 512
            onValueModified: {
                if (root.controller)
                    root.controller.minMemoryMb = value
            }
        }
        Item { Layout.fillWidth: true }
        QQC2.Label { text: qsTrId("home.onboarding.java.memory.max") }
        QQC2.SpinBox {
            id: maxSpin
            from: 128
            to: 65536
            stepSize: 256
            value: root.controller ? root.controller.maxMemoryMb : 2048
            onValueModified: {
                if (root.controller)
                    root.controller.maxMemoryMb = value
            }
        }
    }
}
