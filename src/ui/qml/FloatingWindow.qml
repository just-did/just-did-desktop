import QtQuick
import QtQuick.Controls

Window {
    id: floatingWin
    readonly property bool migrationLocked: !!migrationVM && migrationVM.locked
    flags: Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint | Qt.Tool
    color: "transparent"
    visible: false
    x: Screen.width - width - 20
    y: Screen.height / 2 - height / 2

    property bool expanded: false
    property var mainWindow: null
    property int clickCount: 0
    property bool showHint: false

    width: 180
    height: 36

    JournalPalette { id: theme }

    onExpandedChanged: {
        if (expanded) {
            width = 300
            height = 200
            if (x + width > Screen.width) x = Screen.width - width - 10
            if (y + height > Screen.height) y = Screen.height - height - 10
            if (x < 0) x = 10
            if (y < 0) y = 10
        } else {
            width = 180
            height = 36
        }
    }

    Timer {
        id: clickTimer
        interval: 300
        onTriggered: {
            if (floatingWin.clickCount >= 2)
                floatingWin.expanded = true
            floatingWin.clickCount = 0
        }
    }

    Timer {
        id: hintTimer
        interval: 1000
        onTriggered: floatingWin.showHint = true
    }

    Item {
        anchors.fill: parent

        Rectangle {
            anchors.fill: parent
            visible: !floatingWin.expanded
            radius: 8
            color: floatingWin.showHint ? theme.bluePress : theme.blue

            Rectangle {
                x: 10; width: 20; height: 20; radius: 5
                anchors.verticalCenter: parent.verticalCenter
                color: "#36FFFFFF"
                Rectangle { x: 5; y: 6; width: 10; height: 1; color: theme.paper }
                Rectangle { x: 5; y: 10; width: 10; height: 1; color: theme.paper }
                Rectangle { x: 5; y: 14; width: 6; height: 1; color: theme.paper }
            }

            Label {
                x: 37
                width: parent.width - 45
                anchors.verticalCenter: parent.verticalCenter
                text: floatingWin.showHint ? qsTr("双击记录 · 三击主窗口") : qsTr("刚刚做了什么")
                color: theme.paper
                font.family: theme.face
                font.pixelSize: floatingWin.showHint ? 11 : 13
                font.weight: Font.DemiBold
            }

            MouseArea {
                id: collapseMouseArea
                anchors.fill: parent
                hoverEnabled: true
                property point dragStart: Qt.point(0, 0)
                property bool moved: false
                onEntered: hintTimer.start()
                onExited: {
                    hintTimer.stop()
                    floatingWin.showHint = false
                }
                onPressed: mouse => {
                    dragStart = Qt.point(mouse.x, mouse.y)
                    moved = false
                }
                onPositionChanged: mouse => {
                    if (!pressed) return
                    if (!moved && (Math.abs(mouse.x - dragStart.x) > 3
                        || Math.abs(mouse.y - dragStart.y) > 3))
                        moved = true
                    floatingWin.x += mouse.x - dragStart.x
                    floatingWin.y += mouse.y - dragStart.y
                }
                onClicked: {
                    if (moved) return
                    floatingWin.clickCount++
                    if (floatingWin.clickCount === 1) clickTimer.start()
                    else if (floatingWin.clickCount === 2) clickTimer.restart()
                    else {
                        clickTimer.stop()
                        floatingWin.clickCount = 0
                        floatingWin.visible = false
                        if (floatingWin.mainWindow) floatingWin.mainWindow.visible = true
                    }
                }
            }
        }

        Rectangle {
            anchors.fill: parent
            color: theme.paper
            radius: 10
            border.color: theme.rule
            border.width: 1
            visible: floatingWin.expanded

            Item {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                height: 35

                Label {
                    anchors.left: parent.left
                    anchors.leftMargin: 13
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("记一笔")
                    color: theme.ink
                    font.family: theme.face
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                }
                MouseArea {
                    anchors.fill: parent
                    property point dragStart: Qt.point(0, 0)
                    onPressed: mouse => dragStart = Qt.point(mouse.x, mouse.y)
                    onPositionChanged: mouse => {
                        if (!pressed) return
                        floatingWin.x += mouse.x - dragStart.x
                        floatingWin.y += mouse.y - dragStart.y
                    }
                }
            }

            Rectangle {
                anchors.top: parent.top
                anchors.topMargin: 35
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 30
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                color: theme.tint
                radius: 7
                border.color: inputArea.editing ? theme.blue : theme.rule

                ScrollableTextArea {
                    id: inputArea
                    objectName: "floatingDraftEditor"
                    Component.onCompleted: text = floatingWin.mainWindow ? floatingWin.mainWindow.floatingDraft : ""
                    onTextChanged: if (floatingWin.mainWindow && !appAccess.locked) floatingWin.mainWindow.floatingDraft = text
                    anchors.fill: parent
                    anchors.margins: 4
                    placeholderText: qsTr("刚刚做了什么？")
                    enterSubmits: !floatingWin.migrationLocked
                    autoFocus: true
                    onSubmitRequested: {
                        if (!floatingWin.migrationLocked && inputArea.text.trim() !== "") {
                            floatingInputVM.inputText = inputArea.text
                            floatingInputVM.submitRecord()
                            if (floatingInputVM.inputText === "") {
                                inputArea.text = ""
                                floatingWin.expanded = false
                            }
                        }
                    }
                }
            }

            Label {
                anchors.left: parent.left
                anchors.leftMargin: 13
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 7
                text: floatingWin.migrationLocked ? qsTr("迁移期间暂不能保存") : qsTr("Enter 保存")
                color: floatingWin.migrationLocked ? theme.warning : theme.muted
                font.family: theme.face
                font.pixelSize: 11
            }
        }
    }

    onActiveChanged: {
        if (!active && expanded) expanded = false
    }

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 8
        visible: toastVM.message !== ""
        color: theme.ink
        radius: 6
        width: Math.min(floatingWin.width - 10, floatingToastText.implicitWidth + 20)
        height: floatingToastText.contentHeight + 10
        z: 100

        Text {
            id: floatingToastText
            anchors.centerIn: parent
            width: parent.width - 14
            text: toastVM.message
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: theme.paper
            font.family: theme.face
            font.pixelSize: 11
        }
    }
}
