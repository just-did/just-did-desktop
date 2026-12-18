import QtQuick
import QtQuick.Controls

ApplicationWindow {
    id: appWindow
    visible: false
    width: 680
    height: 640
    minimumWidth: 560
    minimumHeight: 520
    title: "Just Did"
    flags: Qt.FramelessWindowHint | Qt.Window
    color: theme.canvas

    property var floatingWin: null

    function openMigration() { mainContent.openMigration() }
    function openSettings() { mainContent.openSettings() }

    JournalPalette { id: theme }

    Component.onCompleted: {
        const component = Qt.createComponent("FloatingWindow.qml")
        if (component.status === Component.Ready)
            floatingWin = component.createObject(null, { "mainWindow": appWindow })
    }

    Rectangle {
        id: titleBar
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 39
        color: theme.paper

        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: theme.rule
        }

        MouseArea {
            anchors.fill: parent
            property point lastPos: Qt.point(0, 0)
            onPressed: mouse => lastPos = Qt.point(mouse.x, mouse.y)
            onPositionChanged: mouse => {
                if (!pressed) return
                appWindow.x += mouse.x - lastPos.x
                appWindow.y += mouse.y - lastPos.y
            }
        }

        Row {
            anchors.left: parent.left
            anchors.leftMargin: 13
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            Rectangle {
                width: 21; height: 21; radius: 5
                color: theme.blue
                anchors.verticalCenter: parent.verticalCenter
                Rectangle { x: 6; y: 6; width: 9; height: 1; color: theme.paper }
                Rectangle { x: 6; y: 10; width: 9; height: 1; color: theme.paper }
                Rectangle { x: 6; y: 14; width: 5; height: 1; color: theme.paper }
            }

            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("刚刚做了什么")
                color: theme.ink
                font.family: theme.face
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
        }

        Row {
            anchors.right: parent.right
            anchors.rightMargin: 7
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            JournalButton {
                objectName: "openSettingsButton"
                text: qsTr("数据管理")
                compact: true
                Accessible.name: qsTr("打开数据管理")
                onClicked: appWindow.openSettings()
            }
            JournalButton {
                text: "−"
                quiet: true
                compact: true
                Accessible.name: qsTr("切换到悬浮窗")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                enabled: appWindow.floatingWin !== null
                onClicked: {
                    appWindow.visible = false
                    appWindow.floatingWin.visible = true
                }
            }
            JournalButton {
                text: "×"
                quiet: true
                compact: true
                Accessible.name: qsTr("退出应用")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                onClicked: Qt.quit()
            }
        }
    }

    MainWindow {
        id: mainContent
        anchors.top: titleBar.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
    }
}
