import QtQuick

Item {
    id: root
    property string timeText: ""
    property string contentText: ""
    implicitHeight: body.implicitHeight + 21

    JournalPalette { id: theme }

    Rectangle {
        x: 56
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.bottomMargin: -2
        width: 1
        color: theme.rule
    }

    Rectangle {
        x: 54; y: 14
        width: 5; height: 5
        radius: 2.5
        color: theme.blue
    }

    Text {
        x: 0; y: 9
        width: 47
        horizontalAlignment: Text.AlignRight
        text: root.timeText
        textFormat: Text.PlainText
        font.family: theme.face
        font.pixelSize: 11
        font.weight: Font.DemiBold
        color: theme.muted
    }

    TextEdit {
        id: body
        anchors.left: parent.left
        anchors.leftMargin: 69
        anchors.right: parent.right
        anchors.rightMargin: 6
        y: 8
        text: root.contentText
        textFormat: TextEdit.PlainText
        font.family: theme.face
        font.pixelSize: 14
        color: theme.ink
        wrapMode: TextEdit.Wrap
        readOnly: true
        selectByMouse: true
        selectionColor: theme.blue
        selectedTextColor: theme.paper
    }
}
