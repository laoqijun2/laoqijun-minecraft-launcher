import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

ColumnLayout {
    id: root
    property var controller: null
    property string title: "外观"
    spacing: Kirigami.Units.largeSpacing
    signal skipRequested()
    signal signInRequested()
    signal configureJavaRequested()

    // 集成时可把 kde_theme::colorSchemeName() 作为上下文属性 "kdeColorScheme" 传入；
    // 未传入时根据 Kirigami.Theme 的当前背景亮度给出深色/浅色判断。
    readonly property string detectedScheme: {
        if (typeof kdeColorScheme !== "undefined" && kdeColorScheme)
            return kdeColorScheme
        var c = Kirigami.Theme.backgroundColor
        var luminance = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b
        return luminance < 0.5 ? "深色配色（跟随 KDE）" : "浅色配色（跟随 KDE）"
    }

    Kirigami.Heading {
        Layout.fillWidth: true
        level: 2
        text: "KDE 外观"
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "检测到的 KDE 配色方案：" + root.detectedScheme
    }

    QQC2.Label {
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        color: Kirigami.Theme.textColor
        text: "选择「跟随系统」时，启动器配色、图标与字体与当前 KDE 桌面同步；"
              + "也可以按偏好覆盖为深色或浅色。"
    }

    QQC2.ButtonGroup {
        id: appearanceGroup
        buttons: [systemRadio, darkRadio, lightRadio]
    }

    QQC2.RadioButton {
        id: systemRadio
        Layout.fillWidth: true
        text: "跟随系统（推荐，KDE 主题同步）"
        checked: !root.controller || root.controller.appearance === "system"
        onToggled: {
            if (checked && root.controller)
                root.controller.appearance = "system"
        }
    }
    QQC2.RadioButton {
        id: darkRadio
        Layout.fillWidth: true
        text: "始终深色"
        checked: root.controller && root.controller.appearance === "dark"
        onToggled: {
            if (checked && root.controller)
                root.controller.appearance = "dark"
        }
    }
    QQC2.RadioButton {
        id: lightRadio
        Layout.fillWidth: true
        text: "始终浅色"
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
