import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: root
    objectName: "startupFailureWindow"
    width: Math.min(620, Screen.desktopAvailableWidth - 40)
    height: Math.min(560, Screen.desktopAvailableHeight - 48)
    minimumWidth: Math.min(460, Screen.desktopAvailableWidth - 40)
    minimumHeight: Math.min(400, Screen.desktopAvailableHeight - 48)
    visible: false
    title: qsTr("JustDid - \u6570\u636e\u5b89\u5168\u4fdd\u62a4")
    color: theme.canvas
    JournalPalette { id: theme }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 24
        spacing: 16

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 5
            Label {
                text: qsTr("\u65e0\u6cd5\u5b89\u5168\u542f\u52a8")
                color: theme.warning
                font.family: theme.face
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            Label {
                objectName: "startupFailureTitle"
                Layout.fillWidth: true
                text: startupFailure.title
                textFormat: Text.PlainText
                color: theme.ink
                font.family: theme.face
                font.pixelSize: 23
                font.bold: true
                wrapMode: Text.Wrap
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 12
            color: theme.paper
            border.color: theme.rule

            ScrollView {
                id: details
                anchors.fill: parent
                anchors.margins: 18
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ColumnLayout {
                    width: details.availableWidth
                    spacing: 9

                    Label {
                        text: qsTr("\u539f\u56e0")
                        color: theme.ink
                        font.family: theme.face
                        font.pixelSize: 15
                        font.bold: true
                    }
                    Label {
                        objectName: "startupFailureReason"
                        Layout.fillWidth: true
                        text: startupFailure.reason
                        textFormat: Text.PlainText
                        font.family: theme.face
                        font.pixelSize: 14
                        color: theme.muted
                        wrapMode: Text.Wrap
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.rule }
                    Label {
                        text: qsTr("\u5f71\u54cd")
                        color: theme.ink
                        font.family: theme.face
                        font.pixelSize: 15
                        font.bold: true
                    }
                    Label {
                        objectName: "startupFailureImpact"
                        Layout.fillWidth: true
                        text: startupFailure.impact
                        textFormat: Text.PlainText
                        font.family: theme.face
                        font.pixelSize: 14
                        color: theme.muted
                        wrapMode: Text.Wrap
                    }
                    Rectangle { Layout.fillWidth: true; height: 1; color: theme.rule }
                    Label {
                        text: qsTr("\u5efa\u8bae\u5904\u7406")
                        color: theme.ink
                        font.family: theme.face
                        font.pixelSize: 15
                        font.bold: true
                    }
                    Label {
                        objectName: "startupFailureAction"
                        Layout.fillWidth: true
                        text: startupFailure.action
                        textFormat: Text.PlainText
                        font.family: theme.face
                        font.pixelSize: 14
                        color: theme.muted
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Label {
                text: qsTr("\u9519\u8bef\u7801")
                font.family: theme.face
                font.pixelSize: 13
                color: theme.muted
            }
            TextField {
                id: errorCode
                objectName: "startupFailureCode"
                Layout.fillWidth: true
                text: startupFailure.code
                readOnly: true
                selectByMouse: true
                font.pixelSize: 12
                color: theme.ink
                background: Rectangle {
                    color: theme.paper
                    radius: 6
                    border.color: theme.rule
                }
            }
            JournalButton {
                objectName: "copyStartupFailureCode"
                text: qsTr("\u590d\u5236\u9519\u8bef\u7801")
                onClicked: {
                    errorCode.selectAll()
                    errorCode.copy()
                    errorCode.deselect()
                    copiedLabel.visible = true
                    copiedTimer.restart()
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Label {
                id: copiedLabel
                visible: false
                text: qsTr("\u9519\u8bef\u7801\u5df2\u590d\u5236")
                color: theme.blue
                font.family: theme.face
                font.pixelSize: 13
            }
            Timer { id: copiedTimer; interval: 2500; onTriggered: copiedLabel.visible = false }
            Item { Layout.fillWidth: true }
            JournalButton {
                objectName: "exitAfterStartupFailure"
                highlighted: true
                text: qsTr("\u5173\u95ed")
                onClicked: root.close()
            }
        }
    }
}
