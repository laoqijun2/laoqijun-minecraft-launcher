pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import org.kde.kirigami as Kirigami

// Kirigami/QML 首页外壳：显示现有 C++ 核心的本地状态，并通过 HomeController
// 进入暂存的 Widgets 详细界面（安装、模组、启动前检查、诊断等全部功能保留）。
Kirigami.ScrollablePage {
    id: root
    objectName: "homePage"
    title: "本地游戏"

    property var controller: (typeof home !== "undefined" ? home : null)

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: Kirigami.Units.largeSpacing

        Kirigami.AbstractCard {
            Layout.fillWidth: true
            contentItem: ColumnLayout {
                spacing: Kirigami.Units.smallSpacing

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Kirigami.Units.smallSpacing

                    Kirigami.Heading {
                        level: 1
                        text: "本地游戏"
                        color: Kirigami.Theme.textColor
                    }
                    Item { Layout.fillWidth: true }
                    QQC2.Label {
                        text: root.controller ? root.controller.colorScheme : "KDE 主题"
                        color: Kirigami.Theme.neutralTextColor
                    }
                }

                QQC2.Label {
                    objectName: "statusLabel"
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Kirigami.Theme.textColor
                    text: root.controller ? root.controller.statusText
                                          : "未连接首页控制器（home 上下文属性）"
                }

                Kirigami.InlineMessage {
                    Layout.fillWidth: true
                    visible: root.controller && !root.controller.onboardingCompleted
                    type: Kirigami.MessageType.Information
                    text: "首次运行引导尚未完成，可重新运行引导配置 Java、外观、下载源与账号。"
                }
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: width > Kirigami.Units.gridUnit * 38 ? 2 : 1
            rowSpacing: Kirigami.Units.largeSpacing
            columnSpacing: Kirigami.Units.largeSpacing

            Kirigami.AbstractCard {
                Layout.fillWidth: true
                contentItem: ColumnLayout {
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 3
                        text: "游戏实例与 Java"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: root.controller
                            ? "实例数：" + root.controller.instanceCount
                              + (root.controller.instanceNames.length
                                 ? "（" + root.controller.instanceNames.join("、") + "）"
                                 : "（尚未创建实例）")
                            : "—"
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.controller
                            ? "Java 运行时：" + (root.controller.javaVersion || "未就绪")
                              + (root.controller.javaPath ? " · " + root.controller.javaPath : "")
                            : "—"
                    }
                }
            }

            Kirigami.AbstractCard {
                Layout.fillWidth: true
                contentItem: ColumnLayout {
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 3
                        text: "玩家身份"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: root.controller
                            ? root.controller.accountName + "（" + root.controller.accountKind + "）"
                            : "—"
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.controller && root.controller.credentialProtection
                            ? "凭据保护：" + root.controller.credentialProtection
                            : "离线账号仅保存在本机设置中"
                    }
                }
            }

            Kirigami.AbstractCard {
                Layout.fillWidth: true
                contentItem: ColumnLayout {
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 3
                        text: "下载源与代理"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? root.controller.downloadSourceName : "—"
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.controller ? "代理：" + root.controller.proxyName : "—"
                    }
                }
            }

            Kirigami.AbstractCard {
                Layout.fillWidth: true
                contentItem: ColumnLayout {
                    spacing: Kirigami.Units.smallSpacing
                    Kirigami.Heading {
                        Layout.fillWidth: true
                        level: 3
                        text: "外观"
                        color: Kirigami.Theme.textColor
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.textColor
                        text: root.controller ? "主题偏好：" + root.controller.appearance : "—"
                    }
                    QQC2.Label {
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        color: Kirigami.Theme.neutralTextColor
                        text: root.controller
                            ? "当前 KDE 配色：" + root.controller.colorScheme
                              + (root.controller.darkScheme ? "（深色）" : "（浅色）")
                            : "—"
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing

            QQC2.Button {
                objectName: "openClassicButton"
                text: "打开经典界面（完整设置与启动）"
                highlighted: true
                onClicked: {
                    if (root.controller)
                        root.controller.openClassicHome()
                }
            }
            QQC2.Button {
                objectName: "reopenOnboardingButton"
                text: "重新运行首次运行引导"
                onClicked: {
                    if (root.controller)
                        root.controller.reopenOnboarding()
                }
            }
            QQC2.Button {
                objectName: "refreshButton"
                text: "刷新状态"
                onClicked: {
                    if (root.controller)
                        root.controller.refresh()
                }
            }
            Item { Layout.fillWidth: true }
        }

        QQC2.Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: Kirigami.Theme.neutralTextColor
            text: "Kirigami 外壳跟随 KDE 配色与图标主题；安装游戏、创建与导入游戏实例、"
                  + "添加模组、启动前检查与脱敏诊断等完整功能在经典界面中继续可用。"
        }
    }
}
