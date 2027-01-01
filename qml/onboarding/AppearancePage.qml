import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: qsTrId("home.onboarding.step.appearance")
    spacing: Kirigami.Units.largeSpacing
            
    // 集成时可把 kde_theme::colorSchemeName() 作为上下文属性 "kdeColorScheme" 传入；
    // 未传入时根据 Kirigami.Theme 的当前背景亮度给出深色/浅色判断。
    readonly property string detectedScheme: {
        if (typeof kdeColorScheme !== "undefined" && kdeColorScheme)
            return kdeColorScheme
        var c = Kirigami.Theme.backgroundColor
        var luminance = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b
        return luminance < 0.5 ? qsTrId("home.onboarding.appearance.scheme.dark") : qsTrId("home.onboarding.appearance.scheme.light")
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: qsTrId("home.onboarding.appearance.title")
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.appearance.detected").arg(root.detectedScheme)
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: qsTrId("home.onboarding.appearance.intro")
    }

    QQC2.ButtonGroup {
        id: appearanceGroup
        buttons: [systemRadio, darkRadio, lightRadio]
    }

    QQC2.RadioButton {
        id: systemRadio
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.appearance.followSystem")
        checked: !root.controller || root.controller.appearance === "system"
        onToggled: {
            if (checked && root.controller)
                root.controller.appearance = "system"
        }
    }
    QQC2.RadioButton {
        id: darkRadio
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.appearance.alwaysDark")
        checked: root.controller && root.controller.appearance === "dark"
        onToggled: {
            if (checked && root.controller)
                root.controller.appearance = "dark"
        }
    }
    QQC2.RadioButton {
        id: lightRadio
        Layout.fillWidth: true
        text: qsTrId("home.onboarding.appearance.alwaysLight")
        checked: root.controller && root.controller.appearance === "light"
        onToggled: {
            if (checked && root.controller)
                root.controller.appearance = "light"
        }
    }

    Connections {
        target: root.controller
        function onChanged() {
            if (!root.controller)
                return
            systemRadio.checked = root.controller.appearance === "system"
            darkRadio.checked = root.controller.appearance === "dark"
            lightRadio.checked = root.controller.appearance === "light"
        }
    }
}
