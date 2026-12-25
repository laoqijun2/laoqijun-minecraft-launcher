// 测试外壳：把页面装进 Kirigami 窗口，提供 Overlay.overlay 给对话框使用。
import QtQuick
import org.kde.kirigami as Kirigami

Kirigami.ApplicationWindow {
    id: window
    width: 1040
    height: 720
    property string pageSource: ""
    Loader {
        id: loader
        anchors.fill: parent
        source: window.pageSource
    }
}
