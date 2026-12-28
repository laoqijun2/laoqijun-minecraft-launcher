// 整合包界面独立测试外壳：只承载 PackImportPane（Item）；PackExportWindow 由测试直接创建。
import QtQuick
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

QQC2.ApplicationWindow {
    id: win
    objectName: "packuiHarness"
    visible: true
    width: 1000
    height: 780
    color: Kirigami.Theme.backgroundColor
    property string paneSource: ""
    Loader {
        id: paneLoader
        objectName: "paneLoader"
        anchors.fill: parent
        source: win.paneSource
    }
}
