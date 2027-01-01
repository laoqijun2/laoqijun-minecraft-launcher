import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: qsTrId("home.onboarding.step.download")
    spacing: Kirigami.Units.largeSpacing
            
    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: qsTrId("home.onboarding.step.download")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.download.intro")
    }

    QQC2.ButtonGroup {
        id: sourceGroup
        buttons: [autoSource, officialSource, bmclSource]
    }

    QQC2.RadioButton {
        id: autoSource
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.download.source.auto")
        checked: !root.controller || root.controller.downloadSourceMode === 0
        onToggled: {
            if (checked && root.controller)
                root.controller.downloadSourceMode = 0
        }
    }
    QQC2.RadioButton {
        id: officialSource
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.download.source.official")
        checked: root.controller && root.controller.downloadSourceMode === 1
        onToggled: {
            if (checked && root.controller)
                root.controller.downloadSourceMode = 1
        }
    }
    QQC2.RadioButton {
        id: bmclSource
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.download.source.bmcl")
        checked: root.controller && root.controller.downloadSourceMode === 2
        onToggled: {
            if (checked && root.controller)
                root.controller.downloadSourceMode = 2
        }
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 3
        text: qsTrId("home.onboarding.download.proxy.title")
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Kirigami.Units.largeSpacing

        QQC2.Label { text: qsTrId("home.onboarding.download.proxy.mode") }
        QQC2.ComboBox {
            id: proxyCombo
            Layout.preferredWidth: Kirigami.Units.gridUnit * 18
            model: [qsTrId("home.onboarding.download.proxy.system"), qsTrId("home.onboarding.download.proxy.direct"), qsTrId("home.onboarding.download.proxy.http"), qsTrId("home.onboarding.download.proxy.socks5")]
            currentIndex: root.controller ? root.controller.proxyMode : 0
            onActivated: {
                if (root.controller)
                    root.controller.proxyMode = currentIndex
            }
        }
        Item { Layout.fillWidth: true }
    }

    Connections {
        target: root.controller
        function onChanged() {
            if (!root.controller)
                return
            autoSource.checked = root.controller.downloadSourceMode === 0
            officialSource.checked = root.controller.downloadSourceMode === 1
            bmclSource.checked = root.controller.downloadSourceMode === 2
            proxyCombo.currentIndex = root.controller.proxyMode
        }
    }
}
