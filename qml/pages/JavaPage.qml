import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Dialogs
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: "Java 运行时"
    spacing: Kirigami.Units.largeSpacing
    signal skipRequested()
    signal signInRequested()
    signal configureJavaRequested()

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
        text: "Java 运行时"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "填写 Java 可执行文件路径，或让启动器自动检测系统 Java；"
              + "没有可用运行时时可以自动下载官方 Java 运行时。"
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.smallSpacing

        QQC2.TextField {
            id: javaField
            Layout.fillWidth: true
            placeholderText: "例如 /usr/lib/jvm/java-17-openjdk/bin/java"
            text: root.controller ? root.controller.javaPath : ""
            onTextEdited: {
                if (root.controller)
                    root.controller.javaPath = text
            }
        }
        QQC2.Button {
            text: "浏览…"
            onClicked: javaFileDialog.open()
        }
        QQC2.Button {
            text: "自动检测"
            onClicked: {
                if (root.controller)
                    root.controller.detectJava()
            }
        }
    }

    FileDialog {
        id: javaFileDialog
        title: "选择 Java 可执行文件"
        nameFilters: ["Java 可执行文件 (*)", "所有文件 (*)"]
        onAccepted: {
            var path = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
            if (root.controller)
                root.controller.chooseJavaPath(path)
        }
    }

    QQC2.CheckBox {
        id: detectCheck
        Layout.fillWidth: true
        text: "自动检测系统 Java"
        checked: root.controller ? root.controller.autoDetectJava : true
        onToggled: {
            if (root.controller)
                root.controller.autoDetectJava = checked
        }
    }

    QQC2.CheckBox {
        id: downloadCheck
        Layout.fillWidth: true
        text: "未找到时自动下载 Java 运行时"
        checked: root.controller ? root.controller.autoDownloadJava : true
        onToggled: {
            if (root.controller)
                root.controller.autoDownloadJava = checked
        }
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 3
        text: "内存设置"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "按本机内存与游戏实例需求设置 Java 的最小与最大堆内存（MB）。"
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.largeSpacing

        QQC2.Label { text: "最小内存 (MB)" }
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
        QQC2.Label { text: "最大内存 (MB)" }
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
