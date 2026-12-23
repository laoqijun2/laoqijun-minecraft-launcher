import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// 工单 30 的 Qt Quick 候选界面：与维护中的 Qt Widgets 首页做同样的任务
// （恢复上次实例、检查、启动、窗口行为、版本列表滚动、实例切换、安装进度），
// 业务动作全部转交给 QuickBridge -> src/ 中与 Widgets 共用的应用接口。
Window {
    id: root
    objectName: "homeWindow"
    x: 0
    y: 0
    width: 898
    height: 606
    minimumWidth: 680
    visible: true
    title: "本地游戏 · 启动前检查"
    color: "#101718"

    Connections {
        target: bridge
        function onStateChanged() {
            accountCombo.currentIndex = bridge.state.accountIndex
            instanceCombo.currentIndex = bridge.state.instanceIndex
            windowCombo.currentIndex = bridge.state.windowPreference
        }
    }

    Rectangle {
        anchors.fill: parent
        color: "#101718"

        ColumnLayout {
            anchors.fill: parent
            anchors.leftMargin: 34
            anchors.rightMargin: 34
            anchors.topMargin: 20
            anchors.bottomMargin: 20
            spacing: 0

            // 顶栏
            RowLayout {
                Layout.fillWidth: true
                spacing: 9
                Image {
                    source: "qrc:/mountain.svg"
                    sourceSize.width: 34
                    sourceSize.height: 34
                    Layout.preferredWidth: 34
                    Layout.preferredHeight: 34
                }
                Text {
                    text: "本地游戏"
                    color: "#f2f7f6"
                    font.pixelSize: 20
                    font.bold: true
                }
                Text {
                    text: "Minecraft Java 版"
                    color: "#92a7a6"
                    font.pixelSize: 14
                }
                Item { Layout.fillWidth: true }
                Button {
                    objectName: "openCatalog"
                    text: "安装"
                    implicitWidth: 88
                    implicitHeight: 34
                    onClicked: bridge.openCatalog()
                }
                Button {
                    objectName: "browseVersions"
                    text: "浏览版本"
                    implicitWidth: 104
                    implicitHeight: 34
                    onClicked: bridge.openCatalog()
                }
            }

            Item { Layout.preferredHeight: 12 }

            // 横幅：徽标、标题、说明与上次选择
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 140
                radius: 16
                clip: true
                color: "#1b2b2d"
                Image {
                    anchors.fill: parent
                    source: "qrc:/valley.png"
                    fillMode: Image.PreserveAspectCrop
                }
                ColumnLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 30
                    anchors.rightMargin: 24
                    anchors.topMargin: 14
                    anchors.bottomMargin: 14
                    spacing: 0
                    Item { Layout.fillHeight: true }
                    Rectangle {
                        Layout.preferredHeight: 24
                        Layout.preferredWidth: badgeText.implicitWidth + 20
                        radius: 6
                        color: (bridge.state.badge === "需要处理"
                                || bridge.state.badge === "启动失败") ? "#473c30" : "#234641"
                        Text {
                            id: badgeText
                            anchors.centerIn: parent
                            text: bridge.state.badge
                            color: (bridge.state.badge === "需要处理"
                                    || bridge.state.badge === "启动失败") ? "#ffce90" : "#8cecc5"
                            font.pixelSize: 12
                        }
                    }
                    Item { Layout.preferredHeight: 8 }
                    Text {
                        objectName: "title"
                        Layout.fillWidth: true
                        text: bridge.state.title
                        color: "#f2fbf9"
                        font.pixelSize: 30
                        font.bold: true
                        elide: Text.ElideRight
                    }
                    Item { Layout.preferredHeight: 4 }
                    Text {
                        objectName: "description"
                        Layout.fillWidth: true
                        text: bridge.state.description
                        color: "#c6dcd9"
                        font.pixelSize: 14
                        elide: Text.ElideRight
                    }
                    Item { Layout.fillHeight: true }
                }
            }

            Item { Layout.preferredHeight: 14 }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "游戏目录"
                    color: "#edf5f4"
                    font.pixelSize: 14
                    font.bold: true
                    Layout.preferredWidth: 84
                }
                TextField {
                    objectName: "gameField"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    text: bridge.state.gamePath
                    color: "#e2efeb"
                    font.pixelSize: 14
                    selectByMouse: true
                    onEditingFinished: bridge.setGamePath(text)
                    background: Rectangle {
                        color: "#182224"
                        radius: 9
                        border.color: "#324244"
                        border.width: 1
                    }
                }
            }

            Item { Layout.preferredHeight: 8 }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "Java 运行时"
                    color: "#edf5f4"
                    font.pixelSize: 14
                    font.bold: true
                    Layout.preferredWidth: 84
                }
                TextField {
                    objectName: "javaField"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    text: bridge.state.javaPath
                    color: "#e2efeb"
                    font.pixelSize: 14
                    selectByMouse: true
                    onEditingFinished: bridge.setJavaPath(text)
                    background: Rectangle {
                        color: "#182224"
                        radius: 9
                        border.color: "#324244"
                        border.width: 1
                    }
                }
            }

            Item { Layout.preferredHeight: 8 }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "离线玩家名"
                    color: "#edf5f4"
                    font.pixelSize: 14
                    font.bold: true
                    Layout.preferredWidth: 84
                }
                ComboBox {
                    id: accountCombo
                    objectName: "accountCombo"
                    model: bridge.accounts
                    textRole: "name"
                    Layout.preferredWidth: 150
                    Layout.preferredHeight: 38
                    onActivated: function(index) { bridge.selectAccount(index) }
                }
                TextField {
                    objectName: "playerField"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    text: bridge.state.playerName
                    color: "#e2efeb"
                    font.pixelSize: 14
                    onEditingFinished: bridge.setPlayerName(text)
                    background: Rectangle {
                        color: "#182224"
                        radius: 9
                        border.color: "#324244"
                        border.width: 1
                    }
                }
                Button {
                    objectName: "saveAccount"
                    text: "保存账号"
                    Layout.preferredWidth: 96
                    Layout.preferredHeight: 38
                    onClicked: bridge.savePlayer(playerField.text)
                }
            }

            Item { Layout.preferredHeight: 8 }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "游戏实例"
                    color: "#edf5f4"
                    font.pixelSize: 14
                    font.bold: true
                    Layout.preferredWidth: 84
                }
                ComboBox {
                    id: instanceCombo
                    objectName: "instanceCombo"
                    model: bridge.instances
                    textRole: "label"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    onActivated: function(index) { bridge.selectInstance(index) }
                }
            }

            Item { Layout.preferredHeight: 8 }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Text {
                    text: "窗口行为"
                    color: "#edf5f4"
                    font.pixelSize: 14
                    font.bold: true
                    Layout.preferredWidth: 84
                }
                ComboBox {
                    id: windowCombo
                    objectName: "windowCombo"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 38
                    model: [
                        "保持原样（默认）",
                        "成功后隐藏，游戏结束后恢复",
                        "成功后完全退出启动器"
                    ]
                    onActivated: function(index) { bridge.setWindowPreference(index) }
                }
            }

            Item { Layout.fillHeight: true }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Text {
                    objectName: "hint"
                    Layout.fillWidth: true
                    text: bridge.state.hint
                    color: "#a7bcbb"
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Button {
                    objectName: "checkButton"
                    text: bridge.state.checkText
                    Layout.preferredWidth: 150
                    Layout.preferredHeight: 44
                    onClicked: bridge.startCheck()
                }
                Button {
                    objectName: "launchButton"
                    text: "启动游戏"
                    enabled: bridge.state.launchEnabled
                    Layout.preferredWidth: 132
                    Layout.preferredHeight: 44
                    onClicked: bridge.launchOrStop()
                }
            }
        }
    }

    // 版本浏览与安装：与 CatalogDialog 一样是非模态第二个窗口。
    // 基准里两个窗口都在 (0,0)，由 harness 用 XRaiseWindow 决定哪个在前
    //（真实桌面由窗口管理器完成），以适配 Xvfb 指针范围 1280x1024。
    Window {
        id: catalogWindow
        objectName: "catalogWindow"
        x: 0
        y: 0
        width: 1020
        height: 680
        visible: bridge.state.catalogOpen
        title: "浏览官方版本"
        color: "#101718"

        Component.onCompleted: bridge.registerCatalogWindow(catalogWindow)

        Rectangle {
            anchors.fill: parent
            color: "#101718"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 22
                spacing: 12

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    Text {
                        text: "浏览官方版本"
                        color: "#f2f7f6"
                        font.pixelSize: 22
                        font.bold: true
                    }
                    Text {
                        objectName: "catalogStatus"
                        Layout.fillWidth: true
                        text: bridge.state.catalogStatus
                        color: "#a9bdbb"
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 18

                    ListView {
                        id: versionList
                        objectName: "versionList"
                        Layout.preferredWidth: 400
                        Layout.fillHeight: true
                        clip: true
                        model: bridge.versions
                        spacing: 0
                        delegate: Rectangle {
                            objectName: index === 0 ? "versionRow" : ""
                            width: versionList.width
                            height: 32
                            color: index === bridge.state.selectedVersionIndex
                                   ? "#276952"
                                   : (index % 2 === 0 ? "#141d1f" : "#172123")
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                x: 10
                                text: modelData.id
                                color: "#e2efeb"
                                font.pixelSize: 13
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.right: parent.right
                                anchors.rightMargin: 10
                                text: modelData.typeLabel
                                color: "#9fb4b2"
                                font.pixelSize: 12
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: bridge.selectVersion(index)
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        spacing: 8

                        Rectangle {
                            objectName: "previewWatch"
                            Layout.fillWidth: true
                            Layout.preferredHeight: previewCol.implicitHeight + 20
                            color: "#121b1d"
                            border.color: "#2c3c3e"
                            radius: 8
                            ColumnLayout {
                                id: previewCol
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 10
                                spacing: 5
                                Text {
                                    objectName: "previewTitle"
                                    text: bridge.state.previewTitle
                                    color: "#f2f7f6"
                                    font.pixelSize: 20
                                    font.bold: true
                                }
                                Text {
                                    objectName: "previewMeta"
                                    text: bridge.state.previewMeta
                                    color: "#8cecc5"
                                    font.pixelSize: 13
                                }
                            }
                        }

                        Text {
                            objectName: "previewDetails"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            text: bridge.state.previewDetails
                            color: "#dcece9"
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                            verticalAlignment: Text.AlignTop
                        }

                        Text {
                            objectName: "installStatus"
                            Layout.fillWidth: true
                            text: bridge.state.installStatus
                            color: "#8cecc5"
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                            maximumLineCount: 3
                            elide: Text.ElideRight
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            Button {
                                objectName: "installButton"
                                text: bridge.state.installButtonText
                                enabled: bridge.state.installEnabled
                                Layout.preferredWidth: 132
                                Layout.preferredHeight: 40
                                onClicked: bridge.requestInstall()
                            }
                            Button {
                                objectName: "closeCatalog"
                                text: "返回首页"
                                Layout.preferredWidth: 110
                                Layout.preferredHeight: 40
                                onClicked: bridge.closeCatalog()
                            }
                            Item { Layout.fillWidth: true }
                        }
                    }
                }
            }

            // 确认安装（与 Widgets 的 QMessageBox 确认框对应）
            Rectangle {
                visible: bridge.state.confirming
                anchors.fill: parent
                color: "#cc000000"
                Rectangle {
                    width: 560
                    height: 320
                    anchors.centerIn: parent
                    radius: 10
                    color: "#182224"
                    border.color: "#324244"
                    border.width: 1
                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 24
                        spacing: 12
                        Text {
                            text: "确认安装"
                            color: "#f2f7f6"
                            font.pixelSize: 20
                            font.bold: true
                        }
                        Text {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            text: bridge.state.confirmText
                            color: "#dcece9"
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                            verticalAlignment: Text.AlignTop
                        }
                        RowLayout {
                            Layout.alignment: Qt.AlignRight
                            spacing: 10
                            Button {
                                objectName: "confirmInstall"
                                text: "确认安装"
                                Layout.preferredWidth: 120
                                Layout.preferredHeight: 40
                                onClicked: bridge.confirmInstall()
                            }
                            Button {
                                objectName: "cancelInstall"
                                text: "取消"
                                Layout.preferredWidth: 90
                                Layout.preferredHeight: 40
                                onClicked: bridge.cancelInstall()
                            }
                        }
                    }
                }
            }
        }
    }
}
