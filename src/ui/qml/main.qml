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

    property string mainDraft: ""
    property string floatingDraft: ""
    function openMigration() { if (!appAccess.locked && content.item) content.item.openMigration() }
    function openSettings() { if (!appAccess.locked && content.item) content.item.openSettings() }

    JournalPalette { id: theme }

    function prepareFloating() {
        if (appAccess.locked || floatingWin) return
        const component = Qt.createComponent("FloatingWindow.qml")
        if (component.status === Component.Ready)
            floatingWin = component.createObject(null, { "mainWindow": appWindow })
    }

    Component.onCompleted: prepareFloating()
    Connections {
        target: appAccess
        function onLockedChanged() {
            if (appAccess.locked) {
                if (floatingWin) { floatingWin.hide(); floatingWin.destroy(); floatingWin = null }
                appWindow.show()
                appWindow.raise()
                appWindow.requestActivate()
            } else prepareFloating()
        }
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
                objectName: "lockApplication"
                visible: appAccess.enabled && !appAccess.locked
                text: qsTr("锁定"); compact: true
                onClicked: appAccess.lock()
            }
            JournalButton {
                visible: !appAccess.locked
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
                objectName: "switchToFloating"
                Accessible.name: qsTr("切换到悬浮窗")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                visible: !appAccess.locked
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

    Loader {
        id: content
        objectName: "sessionContent"
        sourceComponent: appAccess.locked ? lockedPage : diaryPage
        anchors.top: titleBar.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
    }
    Component { id: lockedPage; UnlockView {} }
    Component { id: diaryPage; MainWindow { hostWindow: appWindow; objectName: "diaryContent" } }
}
